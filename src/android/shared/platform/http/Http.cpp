#include "shared/platform/http/Http.h"

#include <jni.h>
#include <mod/amlmod.h>
#include <pthread.h>

#include <string>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/log/Log.h"

namespace coop::http {

namespace {

JavaVM* g_vm = nullptr;
pthread_key_t g_detachKey;

// A native thread (the server's, the invite code's) attaches on its first request and detaches when it ends: a thread
// that ends attached aborts the whole app.
void DetachThread(void*) { g_vm->DetachCurrentThread(); }

JNIEnv* Env() {
    JNIEnv* env = nullptr;
    if (!g_vm) return nullptr;
    if (g_vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_OK) return env;  // a Java thread, or attached before
    if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    pthread_setspecific(g_detachKey, (void*)1);
    return env;
}

bool Failed(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionClear();  // an IOException: no network, a timeout, an abort
    return true;
}

jmethodID Method(JNIEnv* env, const char* cls, const char* name, const char* sig) {
    jclass c = env->FindClass(cls);
    return c ? env->GetMethodID(c, name, sig) : nullptr;
}

// new URL(url).openConnection() with its timeouts; a local reference, nullptr on a failure
jobject Connect(JNIEnv* env, const std::string& url, int connectMs, int readMs) {
    jclass urlClass = env->FindClass("java/net/URL");
    jmethodID ctor = urlClass ? env->GetMethodID(urlClass, "<init>", "(Ljava/lang/String;)V") : nullptr;
    if (!ctor) return Failed(env), nullptr;
    jobject u = env->NewObject(urlClass, ctor, env->NewStringUTF(url.c_str()));
    if (Failed(env) || !u) return nullptr;
    jobject conn = env->CallObjectMethod(u, env->GetMethodID(urlClass, "openConnection", "()Ljava/net/URLConnection;"));
    if (Failed(env) || !conn) return nullptr;
    const char* http = "java/net/HttpURLConnection";
    env->CallVoidMethod(conn, Method(env, http, "setConnectTimeout", "(I)V"), connectMs);
    env->CallVoidMethod(conn, Method(env, http, "setReadTimeout", "(I)V"), readMs);
    env->CallVoidMethod(conn, Method(env, http, "setUseCaches", "(Z)V"), JNI_FALSE);
    return Failed(env) ? nullptr : conn;
}

void Disconnect(JNIEnv* env, jobject conn) {
    env->CallVoidMethod(conn, Method(env, "java/net/HttpURLConnection", "disconnect", "()V"));
    Failed(env);
}

nat::HttpResponse Request(const std::string& method, const std::string& url, const std::string& body,
                          const std::string& headers, int timeoutMs) {
    nat::HttpResponse resp;
    JNIEnv* env = Env();
    if (!env || env->PushLocalFrame(64) != JNI_OK) return resp;
    const char* http = "java/net/HttpURLConnection";
    if (jobject conn = Connect(env, url, timeoutMs, timeoutMs)) {
        env->CallVoidMethod(conn, Method(env, http, "setRequestMethod", "(Ljava/lang/String;)V"),
                            env->NewStringUTF(method.c_str()));
        bool ok = !Failed(env);  // no JNI call may follow a pending exception
        // "Name: value\r\n" lines, as WinHTTP takes them on the PC
        jmethodID setProperty = Method(env, http, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
        for (size_t at = 0; ok && at < headers.size();) {
            size_t end = headers.find("\r\n", at);
            std::string line = headers.substr(at, end == std::string::npos ? std::string::npos : end - at);
            at = end == std::string::npos ? headers.size() : end + 2;
            size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            size_t value = line.find_first_not_of(' ', colon + 1);
            env->CallVoidMethod(conn, setProperty, env->NewStringUTF(line.substr(0, colon).c_str()),
                                env->NewStringUTF(value == std::string::npos ? "" : line.c_str() + value));
            ok = !Failed(env);
        }
        if (ok && !body.empty()) {
            env->CallVoidMethod(conn, Method(env, http, "setDoOutput", "(Z)V"), JNI_TRUE);
            jobject out = env->CallObjectMethod(conn, Method(env, http, "getOutputStream", "()Ljava/io/OutputStream;"));
            ok = !Failed(env) && out;
            if (ok) {
                jbyteArray bytes = env->NewByteArray((jsize)body.size());
                env->SetByteArrayRegion(bytes, 0, (jsize)body.size(), (const jbyte*)body.data());
                env->CallVoidMethod(out, Method(env, "java/io/OutputStream", "write", "([B)V"), bytes);
                ok = !Failed(env);
                env->CallVoidMethod(out, Method(env, "java/io/OutputStream", "close", "()V"));
                ok = !Failed(env) && ok;
            }
        }
        int status = ok ? env->CallIntMethod(conn, Method(env, http, "getResponseCode", "()I")) : 0;
        if (ok && !Failed(env)) {
            resp.status = status;
            jobject in = env->CallObjectMethod(conn, status >= 400 ? Method(env, http, "getErrorStream", "()Ljava/io/InputStream;")
                                                                   : Method(env, http, "getInputStream", "()Ljava/io/InputStream;"));
            if (!Failed(env) && in) {
                jmethodID read = Method(env, "java/io/InputStream", "read", "([B)I");
                jbyteArray buf = env->NewByteArray(4096);
                jbyte chunk[4096];
                for (;;) {
                    jint n = env->CallIntMethod(in, read, buf);
                    if (Failed(env) || n <= 0) break;
                    env->GetByteArrayRegion(buf, 0, n, chunk);
                    resp.body.append((const char*)chunk, (size_t)n);
                    if (resp.body.size() > 256 * 1024) break;
                }
                env->CallVoidMethod(in, Method(env, "java/io/InputStream", "close", "()V"));
                Failed(env);
            }
        }
        Disconnect(env, conn);
    }
    Failed(env);
    env->PopLocalFrame(nullptr);
    return resp;
}

struct Stream {
    jobject conn, in;
    jbyteArray buf;
};

void* OpenStream(const std::string& url, int connectMs, int readMs) {
    JNIEnv* env = Env();
    if (!env || env->PushLocalFrame(32) != JNI_OK) return nullptr;
    Stream* s = nullptr;
    const char* http = "java/net/HttpURLConnection";
    if (jobject conn = Connect(env, url, connectMs, readMs)) {
        int status = env->CallIntMethod(conn, Method(env, http, "getResponseCode", "()I"));
        jobject in = !Failed(env) && status == 200
                         ? env->CallObjectMethod(conn, Method(env, http, "getInputStream", "()Ljava/io/InputStream;"))
                         : nullptr;
        if (!Failed(env) && in)
            s = new Stream{env->NewGlobalRef(conn), env->NewGlobalRef(in), (jbyteArray)env->NewGlobalRef(env->NewByteArray(4096))};
        else
            Disconnect(env, conn);
    }
    Failed(env);
    env->PopLocalFrame(nullptr);
    return s;
}

int ReadStream(void* stream, char* buf, int size) {
    auto* s = (Stream*)stream;
    JNIEnv* env = Env();
    if (!env || size <= 0) return 0;
    if (size > 4096) size = 4096;
    jint n = env->CallIntMethod(s->in, Method(env, "java/io/InputStream", "read", "([BII)I"), s->buf, 0, size);
    if (Failed(env) || n <= 0) return 0;
    env->GetByteArrayRegion(s->buf, 0, n, (jbyte*)buf);
    return n;
}

// from another thread while ReadStream waits: disconnect() closes the socket and that read throws
void AbortStream(void* stream) {
    if (JNIEnv* env = Env()) Disconnect(env, ((Stream*)stream)->conn);
}

void ReleaseStream(void* stream) {
    auto* s = (Stream*)stream;
    if (JNIEnv* env = Env()) {
        env->CallVoidMethod(s->in, Method(env, "java/io/InputStream", "close", "()V"));
        Failed(env);
        Disconnect(env, s->conn);
        env->DeleteGlobalRef(s->conn);
        env->DeleteGlobalRef(s->in);
        env->DeleteGlobalRef(s->buf);
    }
    delete s;
}

}  // namespace

bool Install() {
    g_vm = aml->GetJavaVM();
    if (!g_vm) {
        if (JNIEnv* env = aml->GetJNIEnvironment()) env->GetJavaVM(&g_vm);  // the loading thread's own
    }
    if (!g_vm || pthread_key_create(&g_detachKey, &DetachThread) != 0) {
        LOGE("no Java VM: the invite code will not work");
        return false;
    }
    nat::HttpBackend backend;
    backend.request = &Request;
    backend.open = &OpenStream;
    backend.read = &ReadStream;
    backend.abort = &AbortStream;
    backend.release = &ReleaseStream;
    nat::SetHttpBackend(backend);
    return true;
}

}  // namespace coop::http
