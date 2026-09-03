/*
 * Copyright (c) 2016-present The ZLMediaKit project authors. All Rights Reserved.
 *
 * SVAC RTP: RFC 3984-compatible packing; NAL headers in ES are GB/T 25724 8-bit form.
 */

#include "SVACRtp.h"
#include "Common/config.h"
#include "Util/File.h"
#include "Util/logger.h"
#include "Util/util.h"
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

using namespace toolkit;

namespace mediakit {

namespace {

struct SvacEsDumpState {
    FILE *fp = nullptr;
    std::string path;
    uint64_t bytes = 0;
    uint64_t frames = 0;
};

std::mutex g_svacEsDumpMutex;
std::map<const void *, SvacEsDumpState> g_svacEsDumpFiles;

void svacEsDumpClose(SvacEsDumpState &st)
{
    if (!st.fp) {
        return;
    }
    fclose(st.fp);
    st.fp = nullptr;
    InfoL << "SVAC RTSP ES dump closed: " << st.path << " (" << st.bytes << " bytes, " << st.frames << " frames)";
}

FILE *svacEsDumpOpen(const void *encoderKey, SvacEsDumpState &st)
{
    GET_CONFIG(int, enabled, Rtsp::kSvacEsDump);
    if (!enabled) {
        return nullptr;
    }

    GET_CONFIG(std::string, parentDir, Rtsp::kSvacEsDumpDir);
    if (parentDir.empty()) {
        parentDir = "./svac_rtsp_es_dump";
    }
    File::create_path(parentDir + "/", 0777);

    char name[64];
    snprintf(name, sizeof(name), "rtsp_svac_%p_%s.es", encoderKey, getTimeStr("%Y%m%d_%H%M%S").c_str());
    st.path = parentDir + "/" + name;
    st.fp = File::create_file(st.path, "wb");
    if (!st.fp) {
        WarnL << "SVAC RTSP ES dump: cannot create " << st.path;
        st.path.clear();
        return nullptr;
    }
    InfoL << "SVAC RTSP ES dump started: " << st.path;
    return st.fp;
}

void svacEsDumpBeforeRtsp(const void *encoderKey, const Frame::Ptr &frame)
{
    if (!encoderKey || !frame || frame->size() == 0) {
        return;
    }

    GET_CONFIG(int, enabled, Rtsp::kSvacEsDump);
    if (!enabled) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_svacEsDumpMutex);
    auto &st = g_svacEsDumpFiles[encoderKey];
    if (!st.fp) {
        svacEsDumpOpen(encoderKey, st);
    }
    if (!st.fp) {
        return;
    }

    const size_t n = fwrite(frame->data(), 1, frame->size(), st.fp);
    if (n != frame->size()) {
        WarnL << "SVAC RTSP ES dump write failed: " << st.path;
        svacEsDumpClose(st);
        g_svacEsDumpFiles.erase(encoderKey);
        return;
    }
    st.bytes += n;
    ++st.frames;
}

} // namespace

#pragma pack(push, 1)

class FuFlags {
public:
#if __BYTE_ORDER == __BIG_ENDIAN
    unsigned start_bit : 1;
    unsigned end_bit : 1;
    unsigned reserved : 1;
    unsigned nal_type : 5;
#else
    unsigned nal_type : 5;
    unsigned reserved : 1;
    unsigned end_bit : 1;
    unsigned start_bit : 1;
#endif
};

#pragma pack(pop)

SVACRtpDecoder::SVACRtpDecoder() { _frame = obtainFrame(); }

SVACFrame::Ptr SVACRtpDecoder::obtainFrame() {
    auto frame = FrameImp::create<SVACFrame>();
    frame->_prefix_size = 4;
    return frame;
}

bool SVACRtpDecoder::inputRtp(const RtpPacket::Ptr &rtp, bool key_pos) {
    (void)key_pos;
    auto seq = rtp->getSeq();
    auto last_is_gop = _is_gop;
    _is_gop = decodeRtp(rtp);
    if (!_gop_dropped && seq != (uint16_t)(_last_seq + 1) && _last_seq) {
        _gop_dropped = true;
        _in_fu = false;
        WarnL << "start drop svac gop, last seq:" << _last_seq << ", rtp:\r\n" << rtp->dumpString();
    }
    _last_seq = seq;
    return _is_gop && !last_is_gop;
}

bool SVACRtpDecoder::singleFrame(const RtpPacket::Ptr &rtp, const uint8_t *ptr, ssize_t size, uint64_t stamp) {
    _frame->_buffer.assign("\x00\x00\x00\x01", 4);
    _frame->_buffer.append((char *)ptr, size);
    _frame->_pts = stamp;
    auto key = _frame->keyFrame() || _frame->configFrame();
    outputFrame(rtp, _frame);
    return key;
}

bool SVACRtpDecoder::unpackStapA(const RtpPacket::Ptr &rtp, const uint8_t *ptr, ssize_t size, uint64_t stamp) {
    auto have_key_frame = false;
    auto end = ptr + size;
    while (ptr + 2 < end) {
        uint16_t len = (ptr[0] << 8) | ptr[1];
        if (!len || ptr + len > end) {
            WarnL << "invalid svac stap-a size:" << len << ", rtp:\r\n" << rtp->dumpString();
            _gop_dropped = true;
            break;
        }
        ptr += 2;
        if (singleFrame(rtp, ptr, len, stamp)) {
            have_key_frame = true;
        }
        ptr += len;
    }
    return have_key_frame;
}

bool SVACRtpDecoder::mergeFu(const RtpPacket::Ptr &rtp, const uint8_t *ptr, ssize_t size, uint64_t stamp, uint16_t seq) {
    auto nal_suffix = *ptr & (~0x1F);
    FuFlags *fu = (FuFlags *)(ptr + 1);
    if (fu->start_bit) {
        _frame->_buffer.assign("\x00\x00\x00\x01", 4);
        _frame->_buffer.push_back(nal_suffix | fu->nal_type);
        _frame->_pts = stamp;
        _fu_dropped = false;
        _in_fu = true;
    }

    if (_fu_dropped) {
        _in_fu = false;
        return false;
    }

    if (!fu->start_bit && seq != (uint16_t)(_last_seq + 1)) {
        _fu_dropped = true;
        _in_fu = false;
        _frame->_buffer.clear();
        return false;
    }

    _frame->_buffer.append((char *)ptr + 2, size - 2);

    if (!fu->end_bit) {
        return fu->start_bit ? (_frame->keyFrame() || _frame->configFrame()) : false;
    }

    _fu_dropped = true;
    _in_fu = false;
    outputFrame(rtp, _frame);
    return false;
}

bool SVACRtpDecoder::decodeRtp(const RtpPacket::Ptr &rtp) {
    auto payload_size = rtp->getPayloadSize();
    if (payload_size <= 0) {
        return false;
    }
    auto frame = rtp->getPayload();
    auto stamp = rtp->getStampMS();
    auto seq = rtp->getSeq();
    int pack = frame[0] & 0x1F;

    switch (pack) {
        case 24: return unpackStapA(rtp, frame + 1, payload_size - 1, stamp);

        case 28: {
            // 非 FU 起始且未处于 FU 组装：首字节低 5 位可能恰为 28（SVAC NAL 头组合），按单 NAL 处理
            if (payload_size >= 2 && !(frame[1] & 0x80) && !_in_fu) {
                return singleFrame(rtp, frame, payload_size, stamp);
            }
            return mergeFu(rtp, frame, payload_size, stamp, seq);
        }

        default: {
            if (pack < 24 && pack > 0) {
                return singleFrame(rtp, frame, payload_size, stamp);
            }
            _gop_dropped = true;
            WarnL << "unsupported svac rtp packing, first octet low5:" << pack << ", rtp:\r\n" << rtp->dumpString();
            return false;
        }
    }
}

void SVACRtpDecoder::outputFrame(const RtpPacket::Ptr &rtp, const SVACFrame::Ptr &frame) {
    if (frame->dropAble()) {
        frame->_dts = frame->_pts;
    } else {
        _dts_generator.getDts(frame->_pts, frame->_dts);
    }

    if (frame->keyFrame() && _gop_dropped) {
        _gop_dropped = false;
        InfoL << "new svac gop received, rtp:\r\n" << rtp->dumpString();
    }
    if (!_gop_dropped || frame->configFrame()) {
        RtpCodec::inputFrame(frame);
    }
    _frame = obtainFrame();
}

// ---------------------------------------------------------------------------
// Encoder: I 帧 SPS+PPS+SEC+VCL 尽量同一 STAP-A；否则 STAP-A(参数集)+VCL。
//         P 帧 SEC+VCL 尽量同一 STAP-A；否则先发 SEC 再发 VCL。

static size_t stapPayloadBytes(const std::vector<std::pair<const char *, size_t>> &nals) {
    size_t t = 1;
    for (auto &n : nals) {
        t += 2 + n.second;
    }
    return t;
}

void SVACRtpEncoder::packRtpStapAMulti(const std::vector<std::pair<const char *, size_t>> &nals, uint64_t pts, bool is_mark, bool gop_pos) {
    if (nals.empty()) {
        return;
    }
    if (nals.size() == 1) {
        packRtpSmallFrame(nals[0].first, nals[0].second, pts, is_mark, gop_pos);
        return;
    }
    size_t total = stapPayloadBytes(nals);
    auto rtp = getRtpInfo().makeRtp(TrackVideo, nullptr, total, is_mark, pts);
    uint8_t *p = rtp->getPayload();
    *p++ = (uint8_t(nals[0].first[0]) & 0xE0) | 24;
    for (auto &nal : nals) {
        uint16_t sz = (uint16_t)nal.second;
        *p++ = (uint8_t)((sz >> 8) & 0xFF);
        *p++ = (uint8_t)(sz & 0xFF);
        memcpy(p, nal.first, nal.second);
        p += nal.second;
    }
    RtpCodec::inputRtp(rtp, gop_pos);
}

void SVACRtpEncoder::insertConfigFrame(uint64_t pts, bool with_sps) {
    if (with_sps && _sps) {
        packRtp(_sps->data() + _sps->prefixSize(), _sps->size() - _sps->prefixSize(), pts, false, true);
    }
    if (_pps) {
        packRtp(_pps->data() + _pps->prefixSize(), _pps->size() - _pps->prefixSize(), pts, false, false);
    }
    if (_sec) {
        packRtp(_sec->data() + _sec->prefixSize(), _sec->size() - _sec->prefixSize(), pts, false, false);
    }
}

void SVACRtpEncoder::packRtp(const char *ptr, size_t len, uint64_t pts, bool is_mark, bool gop_pos) {
    auto max_size = getRtpInfo().getMaxSize();
    if (len + 3 <= max_size) {
        packRtpSmallFrame(ptr, len, pts, is_mark, gop_pos);
    } else {
        packRtpFu(ptr, len, pts, is_mark, gop_pos);
    }
}

void SVACRtpEncoder::packRtpFu(const char *ptr, size_t len, uint64_t pts, bool is_mark, bool gop_pos) {
    auto packet_size = getRtpInfo().getMaxSize() - 2;
    if (len <= packet_size + 1) {
        packRtpSmallFrame(ptr, len, pts, is_mark, gop_pos);
        return;
    }

    auto fu_char_0 = (ptr[0] & (~0x1F)) | 28;
    auto fu_char_1 = ptr[0] & 0x1F;
    FuFlags *fu_flags = (FuFlags *)(&fu_char_1);
    fu_flags->start_bit = 1;

    size_t offset = 1;
    while (!fu_flags->end_bit) {
        if (!fu_flags->start_bit && len <= offset + packet_size) {
            packet_size = len - offset;
            fu_flags->end_bit = 1;
        }

        auto rtp = getRtpInfo().makeRtp(TrackVideo, nullptr, packet_size + 2, fu_flags->end_bit && is_mark, pts);
        uint8_t *payload = rtp->getPayload();
        payload[0] = fu_char_0;
        payload[1] = fu_char_1;
        memcpy(payload + 2, (uint8_t *)ptr + offset, packet_size);
        RtpCodec::inputRtp(rtp, gop_pos);

        offset += packet_size;
        fu_flags->start_bit = 0;
    }
}

void SVACRtpEncoder::packRtpSmallFrame(const char *data, size_t len, uint64_t pts, bool is_mark, bool gop_pos) {
    GET_CONFIG(bool, h264_stap_a, Rtp::kH264StapA);
    if (h264_stap_a) {
        packRtpStapA(data, len, pts, is_mark, gop_pos);
    } else {
        packRtpSingleNalu(data, len, pts, is_mark, gop_pos);
    }
}

void SVACRtpEncoder::packRtpStapA(const char *ptr, size_t len, uint64_t pts, bool is_mark, bool gop_pos) {
    auto rtp = getRtpInfo().makeRtp(TrackVideo, nullptr, len + 3, is_mark, pts);
    uint8_t *payload = rtp->getPayload();
    payload[0] = (ptr[0] & (~0x1F)) | 24;
    payload[1] = (len >> 8) & 0xFF;
    payload[2] = len & 0xff;
    memcpy(payload + 3, (uint8_t *)ptr, len);
    RtpCodec::inputRtp(rtp, gop_pos);
}

void SVACRtpEncoder::packRtpSingleNalu(const char *data, size_t len, uint64_t pts, bool is_mark, bool gop_pos) {
    RtpCodec::inputRtp(getRtpInfo().makeRtp(TrackVideo, data, len, is_mark, pts), gop_pos);
}

void SVACRtpEncoder::bindLastFrame(const Frame::Ptr &frame) {
    _last_frame = Frame::getCacheAbleFrame(frame);
    _last_sps = _sps;
    _last_pps = _pps;
    _last_sec = _sec;
}

void SVACRtpEncoder::packLastFrame(bool is_mark) {
    if (!_last_frame) {
        return;
    }
    auto sps = _sps;
    auto pps = _pps;
    auto sec = _sec;
    _sps = _last_sps;
    _pps = _last_pps;
    _sec = _last_sec;
    inputFrame_l(_last_frame, is_mark);
    _sps = sps;
    _pps = pps;
    _sec = sec;
    _last_frame = nullptr;
    _last_sps = nullptr;
    _last_pps = nullptr;
    _last_sec = nullptr;
}

bool SVACRtpEncoder::inputFrame(const Frame::Ptr &frame) {
    svacEsDumpBeforeRtsp(this, frame);

    auto ptr = frame->data() + frame->prefixSize();
    if (frame->size() <= frame->prefixSize()) {
        return false;
    }
    switch (SVAC_NAL_TYPE(*ptr)) {
        case SVACFrame::NAL_SPS: {
            _sps = Frame::getCacheAbleFrame(frame);
            return true;
        }
        case SVACFrame::NAL_PPS: {
            // 只更新缓存，不 flush：延迟帧已绑定入队时的 PPS；提前 flush 会让大帧 FU 突发。
            _pps = Frame::getCacheAbleFrame(frame);
            return true;
        }
        case SVACFrame::NAL_SEC: {
            _sec = Frame::getCacheAbleFrame(frame);
            return true;
        }
        default: break;
    }

    GET_CONFIG(int, lowLatency, Rtp::kLowLatency);
    if (lowLatency) {
        if (_last_frame) {
            packLastFrame(true);
        }
        inputFrame_l(frame, true);
    } else {
        if (_last_frame) {
            packLastFrame(_last_frame->pts() != frame->pts());
        }
        bindLastFrame(frame);
    }
    return true;
}

void SVACRtpEncoder::flush() {
    packLastFrame(true);
}

bool SVACRtpEncoder::inputFrame_l(const Frame::Ptr &frame, bool is_mark) {
    const char *vcl = frame->data() + frame->prefixSize();
    size_t vcl_len = frame->size() - frame->prefixSize();
    uint64_t pts = frame->pts();
    auto max_size = getRtpInfo().getMaxSize();
    const int nal_type = SVAC_NAL_TYPE(*vcl);
    const bool is_idr = (nal_type == SVACFrame::NAL_IDR_TILE || nal_type == SVACFrame::NAL_SVC_IDR);

    // Track 会把紧跟 PPS 的 P 标成 keyFrame；SVAC 仍只需 PPS+SEC，SPS 仅 IDR 需要。
    if (frame->keyFrame() || is_idr) {
        std::vector<std::pair<const char *, size_t>> nals;
        if (is_idr && _sps && _sps->size() > _sps->prefixSize()) {
            nals.emplace_back(_sps->data() + _sps->prefixSize(), _sps->size() - _sps->prefixSize());
        }
        if (_pps && _pps->size() > _pps->prefixSize()) {
            nals.emplace_back(_pps->data() + _pps->prefixSize(), _pps->size() - _pps->prefixSize());
        }
        if (_sec && _sec->size() > _sec->prefixSize()) {
            nals.emplace_back(_sec->data() + _sec->prefixSize(), _sec->size() - _sec->prefixSize());
        }
        nals.emplace_back(vcl, vcl_len);

        if (nals.size() == 1) {
            packRtp(vcl, vcl_len, pts, is_mark, is_idr);
            return true;
        }
        if (stapPayloadBytes(nals) <= max_size) {
            packRtpStapAMulti(nals, pts, is_mark, is_idr);
            return true;
        }

        std::vector<std::pair<const char *, size_t>> cfg;
        if (is_idr && _sps && _sps->size() > _sps->prefixSize()) {
            cfg.emplace_back(_sps->data() + _sps->prefixSize(), _sps->size() - _sps->prefixSize());
        }
        if (_pps && _pps->size() > _pps->prefixSize()) {
            cfg.emplace_back(_pps->data() + _pps->prefixSize(), _pps->size() - _pps->prefixSize());
        }
        if (_sec && _sec->size() > _sec->prefixSize()) {
            cfg.emplace_back(_sec->data() + _sec->prefixSize(), _sec->size() - _sec->prefixSize());
        }
        if (!cfg.empty() && stapPayloadBytes(cfg) <= max_size) {
            packRtpStapAMulti(cfg, pts, false, is_idr);
            packRtp(vcl, vcl_len, pts, is_mark, false);
            return true;
        }
        insertConfigFrame(pts, is_idr);
        packRtp(vcl, vcl_len, pts, is_mark, false);
        return true;
    }

    if (_pps && _pps->size() > _pps->prefixSize()) {
        const char *pps_p = _pps->data() + _pps->prefixSize();
        size_t pps_len = _pps->size() - _pps->prefixSize();
        if (_sec && _sec->size() > _sec->prefixSize()) {
            const char *sec_p = _sec->data() + _sec->prefixSize();
            size_t sec_len = _sec->size() - _sec->prefixSize();
            std::vector<std::pair<const char *, size_t>> nals = { { pps_p, pps_len }, { sec_p, sec_len }, { vcl, vcl_len } };
            if (stapPayloadBytes(nals) <= max_size) {
                packRtpStapAMulti(nals, pts, is_mark, false);
                return true;
            }
            std::vector<std::pair<const char *, size_t>> cfg = { { pps_p, pps_len }, { sec_p, sec_len } };
            if (stapPayloadBytes(cfg) <= max_size) {
                packRtpStapAMulti(cfg, pts, false, false);
                packRtp(vcl, vcl_len, pts, is_mark, false);
                return true;
            }
            packRtp(pps_p, pps_len, pts, false, false);
            packRtp(sec_p, sec_len, pts, false, false);
            packRtp(vcl, vcl_len, pts, is_mark, false);
            return true;
        }
        packRtp(pps_p, pps_len, pts, false, false);
    }

    if (_sec && _sec->size() > _sec->prefixSize()) {
        const char *sec_p = _sec->data() + _sec->prefixSize();
        size_t sec_len = _sec->size() - _sec->prefixSize();
        std::vector<std::pair<const char *, size_t>> nals = { { sec_p, sec_len }, { vcl, vcl_len } };
        if (stapPayloadBytes(nals) <= max_size) {
            packRtpStapAMulti(nals, pts, is_mark, false);
            return true;
        }
        packRtp(sec_p, sec_len, pts, false, false);
        packRtp(vcl, vcl_len, pts, is_mark, false);
        return true;
    }
    packRtp(vcl, vcl_len, pts, is_mark, false);
    return true;
}

} // namespace mediakit
