#pragma once

#include <cstdint>
#include <vector>

namespace coop::radio {

// Where the track the radio's stream names sounds now, ms into it. The stream (CAEStreamingChannel of 2.11.311, read
// with REA) keeps up to 7 buffers of 0x24000 bytes queued ahead of the sound and goes on to the next track's decoder as
// it fills them, so the track it names changes seconds before the sound does (about 20 s with the radio's 22 kHz
// tracks); its play time counts the bytes played since it was prepared, through every track that followed without a
// break. A track's own point is what its decoder has given so far, from where it began, less what is queued and not
// played yet. Below zero the sound is still in a track before it.
//   raw      ms played since the stream was prepared (CAEStreamingChannel::GetPlayTime)
//   rate     the frequency that play time is counted with (the channel's +0x28)
//   playing  buffers played, mod 256, and
//   queued   buffers queued from the playing one on, both as of the channel's last service (+0x39, +0x3B)
//   decoded  ms the track's decoder has given (CAEMP3Decoder +0x34)
//   cursor   where in the track that decoder began
inline int64_t TrackPoint(int64_t raw, int64_t rate, uint8_t playing, uint8_t queued, int64_t decoded, int64_t cursor) {
    constexpr int64_t kBuffer = 0x24000;
    if (rate <= 0 || raw < 0) return raw + cursor;
    int64_t now = raw * rate / 500 / kBuffer;
    int64_t since = (now - playing) & 0xFF;  // the sound went into the next buffer after that service
    if (since > 1) return raw + cursor;      // not the stream these numbers are of
    int64_t written = (now - since + queued) * kBuffer * 500 / rate;
    return cursor + decoded - (written - raw);
}

// The tracks a stream's decoder went through since the stream was prepared, the latest (the decoder's) last, each with
// the play time its sound begins at: which of them sounds now.
struct StreamTrack {
    int32_t track = -1;
    int8_t type = 6, index = -1;  // the radio's (eTrackType, the song's number): sent on with the track
    int32_t length = 0;           // ms, 0 while not known
    bool followed = false;        // it came after another one without a break
    int64_t cursor = 0;           // ms into it the stream was prepared at (the first one's)
    int64_t startMs = 0;          // the stream's play time at its first sound (below 0: begun at a point)
};

class StreamTracks {
public:
    // the stream is prepared for it, to begin `cursor` ms in
    void Started(StreamTrack t, int64_t cursor) {
        t.followed = false, t.cursor = cursor, t.startMs = -cursor;
        m_list.assign(1, t);
        m_lastRaw = -1, m_strayMs = 0, m_guessed = false;
    }
    // the decoder went on to it; `point` is its TrackPoint (cursor 0) at play time `raw`
    void Followed(StreamTrack t, int64_t raw, int64_t point) {
        if (m_list.empty()) return;  // the stream's start was not seen: Sounding begins the list
        t.followed = true, t.cursor = 0, t.startMs = raw - point;
        m_list.push_back(t);
        m_guessed = false;
        if (m_list.size() > 16) m_list.erase(m_list.begin());
    }
    // where the track the decoder is on began (for its TrackPoint)
    int64_t CursorOf(int32_t decoderTrack) const {
        return !m_list.empty() && m_list.back().track == decoderTrack ? m_list.back().cursor : 0;
    }
    // The one that sounds at play time `raw` and how far in (null: not known). `decoder` is the track the stream's
    // decoder is on and `point` its TrackPoint; those over are dropped, so the sounding one is first after it.
    const StreamTrack* Sounding(const StreamTrack& decoder, int64_t raw, int64_t point, uint64_t nowMs, int64_t& pos) {
        if (raw < m_lastRaw - 1000) m_list.clear();  // the play time went back: prepared anew with no start seen
        m_lastRaw = raw;
        // The decoder on a track the list does not end with: it has just gone on and Followed comes this frame. Longer
        // than that, the list is not this stream's.
        bool stray = !m_list.empty() && m_list.back().track != decoder.track;
        if (!stray) m_strayMs = 0;
        else if (!m_strayMs) m_strayMs = nowMs ? nowMs : 1;
        else if (nowMs - m_strayMs > 2000) m_list.clear(), stray = false, m_strayMs = 0;
        if (m_list.empty()) {
            m_list.assign(1, decoder);
            m_list[0].followed = point < 0, m_list[0].cursor = 0;
            m_guessed = true;
        }
        if (!stray) {
            // A start told by Started or Followed is exact and stays. One found here is read again each time: a track
            // that ended with nothing given to the stream after it has silence written behind it, and its point reads
            // late by that much.
            if (m_guessed) m_list.back().startMs = raw - point;
            if (decoder.length > 0) m_list.back().length = decoder.length;
        }
        size_t i = m_list.size() - 1;
        while (i > 0 && m_list[i].startMs > raw) --i;
        m_list.erase(m_list.begin(), m_list.begin() + i);
        if (m_list[0].startMs > raw) return nullptr;
        pos = raw - m_list[0].startMs;
        return &m_list[0];
    }
    const std::vector<StreamTrack>& List() const { return m_list; }
    void Clear() { m_list.clear(), m_lastRaw = -1, m_strayMs = 0, m_guessed = false; }

private:
    std::vector<StreamTrack> m_list;
    int64_t m_lastRaw = -1;
    uint64_t m_strayMs = 0;
    bool m_guessed = false;  // the last one's start was found by Sounding, not told
};

}  // namespace coop::radio
