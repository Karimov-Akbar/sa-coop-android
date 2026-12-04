#include "shared/platform/localnet/LocalNet.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <ifaddrs.h>
#include <jni.h>
#include <mod/amlmod.h>
#include <net/if.h>
#include <netinet/in.h>

#include <cstring>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

namespace coop::localnet {

namespace {

// the interfaces of a local network by their names: Wi-Fi (wlan), a hotspot (swlan on Samsung, ap, softap, a second
// wlan), Wi-Fi Direct (p2p), USB tethering (rndis, usb, ncm), Bluetooth tethering (bt-pan), Ethernet. Not mobile data
// (rmnet, ccmni, seth, clat) nor a VPN (tun, ipsec), whose private addresses are the carrier's or the VPN's.
bool LocalName(const char* n) {
    for (const char* p : {"wlan", "swlan", "ap", "softap", "p2p", "wigig", "rndis", "usb", "ncm", "bt-pan", "eth"})
        if (!strncmp(n, p, strlen(p))) return true;
    return false;
}

JNIEnv* Env() {
    JavaVM* vm = aml ? aml->GetJavaVM() : nullptr;
    JNIEnv* env = nullptr;
    if (!vm) return nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    return env;
}

}  // namespace

std::vector<Iface> LocalInterfaces() {
    std::vector<Iface> out;
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return out;
    for (ifaddrs* a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_netmask || !a->ifa_name) continue;
        if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK) || !LocalName(a->ifa_name)) continue;
        uint32_t ip = ((sockaddr_in*)a->ifa_addr)->sin_addr.s_addr, mask = ((sockaddr_in*)a->ifa_netmask)->sin_addr.s_addr;
        if (!ip || !nat::IsPrivateIp(ip) || (ntohl(ip) >> 24) == 127) continue;
        out.push_back({a->ifa_name, ip, mask});
    }
    freeifaddrs(list);
    return out;
}

bool InSubnetOf(uint32_t ip, const std::string& iface) {
    for (const Iface& i : LocalInterfaces())
        if (i.name == iface && (ip & i.mask) == (i.ip & i.mask)) return true;
    return false;
}

// ConnectivityManager.getAllNetworks(), the first with TRANSPORT_WIFI: Network.getNetworkHandle(), its
// LinkProperties' interface and the gateway of its default IPv4 route. Every Java call is checked: a missing method
// (an old system) or an exception ends the look with what it has.
Wifi FindWifi() {
    Wifi w;
    JNIEnv* env = Env();
    jobject ctx = env ? aml->GetAppContextObject() : nullptr;
    if (!ctx || env->PushLocalFrame(64) != JNI_OK) return w;
    auto bad = [env](bool fail) {
        if (env->ExceptionCheck()) env->ExceptionClear(), fail = true;
        return fail;
    };
    jclass ctxCls = env->FindClass("android/content/Context"), cmCls = env->FindClass("android/net/ConnectivityManager");
    jclass capsCls = env->FindClass("android/net/NetworkCapabilities"), netCls = env->FindClass("android/net/Network");
    jclass lpCls = env->FindClass("android/net/LinkProperties"), routeCls = env->FindClass("android/net/RouteInfo");
    jclass listCls = env->FindClass("java/util/List"), inetCls = env->FindClass("java/net/InetAddress");
    if (bad(!ctxCls || !cmCls || !capsCls || !netCls || !lpCls || !routeCls || !listCls || !inetCls)) return env->PopLocalFrame(nullptr), w;
    jmethodID service = env->GetMethodID(ctxCls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jmethodID all = env->GetMethodID(cmCls, "getAllNetworks", "()[Landroid/net/Network;");
    jmethodID capsOf = env->GetMethodID(cmCls, "getNetworkCapabilities", "(Landroid/net/Network;)Landroid/net/NetworkCapabilities;");
    jmethodID propsOf = env->GetMethodID(cmCls, "getLinkProperties", "(Landroid/net/Network;)Landroid/net/LinkProperties;");
    jmethodID hasTransport = env->GetMethodID(capsCls, "hasTransport", "(I)Z");
    jmethodID handleOf = env->GetMethodID(netCls, "getNetworkHandle", "()J");
    jmethodID ifaceOf = env->GetMethodID(lpCls, "getInterfaceName", "()Ljava/lang/String;");
    jmethodID routesOf = env->GetMethodID(lpCls, "getRoutes", "()Ljava/util/List;");
    jmethodID isDefault = env->GetMethodID(routeCls, "isDefaultRoute", "()Z");
    jmethodID gatewayOf = env->GetMethodID(routeCls, "getGateway", "()Ljava/net/InetAddress;");
    jmethodID size = env->GetMethodID(listCls, "size", "()I"), at = env->GetMethodID(listCls, "get", "(I)Ljava/lang/Object;");
    jmethodID bytesOf = env->GetMethodID(inetCls, "getAddress", "()[B");
    if (bad(!service || !all || !capsOf || !propsOf || !hasTransport || !handleOf || !ifaceOf || !routesOf || !isDefault ||
            !gatewayOf || !size || !at || !bytesOf))
        return env->PopLocalFrame(nullptr), w;
    jobject cm = env->CallObjectMethod(ctx, service, env->NewStringUTF("connectivity"));
    auto nets = cm && !bad(false) ? (jobjectArray)env->CallObjectMethod(cm, all) : nullptr;
    jsize n = nets && !bad(false) ? env->GetArrayLength(nets) : 0;
    for (jsize i = 0; i < n && !w.handle; ++i) {
        jobject net = env->GetObjectArrayElement(nets, i);
        jobject caps = net ? env->CallObjectMethod(cm, capsOf, net) : nullptr;
        if (bad(!caps) || !env->CallBooleanMethod(caps, hasTransport, 1 /* TRANSPORT_WIFI */) || bad(false)) continue;
        jlong handle = env->CallLongMethod(net, handleOf);
        if (bad(false)) continue;
        w.handle = (uint64_t)handle;
        jobject lp = env->CallObjectMethod(cm, propsOf, net);
        if (bad(!lp)) break;
        if (auto name = (jstring)env->CallObjectMethod(lp, ifaceOf); name && !bad(false)) {
            const char* c = env->GetStringUTFChars(name, nullptr);
            if (c) w.iface = c, env->ReleaseStringUTFChars(name, c);
        }
        jobject routes = env->CallObjectMethod(lp, routesOf);
        jint count = routes && !bad(false) ? env->CallIntMethod(routes, size) : 0;
        for (jint k = 0; k < count && !bad(false) && !w.gateway; ++k) {
            jobject r = env->CallObjectMethod(routes, at, k);
            if (bad(!r) || !env->CallBooleanMethod(r, isDefault) || bad(false)) continue;
            jobject gw = env->CallObjectMethod(r, gatewayOf);
            auto raw = gw && !bad(false) ? (jbyteArray)env->CallObjectMethod(gw, bytesOf) : nullptr;
            if (!raw || bad(false) || env->GetArrayLength(raw) != 4) continue;  // an IPv6 one
            env->GetByteArrayRegion(raw, 0, 4, (jbyte*)&w.gateway);         // the address's bytes in network order
        }
    }
    bad(false);
    env->PopLocalFrame(nullptr);
    return w;
}

bool Bind(int fd, uint64_t handle) {
    // <android/multinetwork.h>, API 23, in libandroid.so (the mod links no libandroid)
    using SetSockNetwork = int (*)(uint64_t, int);
    static SetSockNetwork set = [] {
        void* lib = dlopen("libandroid.so", RTLD_NOW);
        return lib ? (SetSockNetwork)dlsym(lib, "android_setsocknetwork") : nullptr;
    }();
    return set && handle && fd >= 0 && set(handle, fd) == 0;
}

std::vector<Address> HostAddresses(uint16_t port) {
    static std::vector<Address> cached;
    static uint64_t at = 0;
    static uint16_t forPort = 0;
    if (at && NowMs() - at < 3000 && forPort == port) return cached;
    at = NowMs(), forPort = port;
    cached.clear();
    // the Wi-Fi this phone is a client of is "the same network"; every other local interface is its own hotspot or
    // tethering. With no Wi-Fi known (Java out of reach), the interface of the default route stands for it.
    Wifi wifi = FindWifi();
    uint32_t def = nat::LocalIp();
    for (const Iface& i : LocalInterfaces()) {
        bool client = !wifi.iface.empty() ? i.name == wifi.iface : i.ip == def;
        cached.push_back({!client, Format("%s:%u", nat::IpToString(i.ip).c_str(), port)});
    }
    return cached;
}

}  // namespace coop::localnet
