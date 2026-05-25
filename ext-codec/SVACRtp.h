/*
 * Copyright (c) 2016-present The ZLMediaKit project authors. All Rights Reserved.
 *
 * SVAC over RTP: RFC 3984 风格（单 NAL、STAP-A=24、FU-A=28）。
 * 编码侧：I 帧将 SPS+PPS+SEC 与 VCL 尽量打入同一 STAP-A；P 帧将 SEC 与 VCL 尽量同一 STAP-A（受 MTU 限制时可拆成多包）。
 */
#ifndef ZLMEDIAKIT_SVACRTP_H
#define ZLMEDIAKIT_SVACRTP_H

#include <utility>
#include <vector>
#include "SVAC.h"
#include "Common/Stamp.h"
#include "Rtsp/RtpCodec.h"

namespace mediakit {

class SVACRtpDecoder : public RtpCodec {
public:
    using Ptr = std::shared_ptr<SVACRtpDecoder>;

    SVACRtpDecoder();

    bool inputRtp(const RtpPacket::Ptr &rtp, bool key_pos = true) override;

private:
    bool singleFrame(const RtpPacket::Ptr &rtp, const uint8_t *ptr, ssize_t size, uint64_t stamp);
    bool unpackStapA(const RtpPacket::Ptr &rtp, const uint8_t *ptr, ssize_t size, uint64_t stamp);
    bool mergeFu(const RtpPacket::Ptr &rtp, const uint8_t *ptr, ssize_t size, uint64_t stamp, uint16_t seq);

    bool decodeRtp(const RtpPacket::Ptr &rtp);
    SVACFrame::Ptr obtainFrame();
    void outputFrame(const RtpPacket::Ptr &rtp, const SVACFrame::Ptr &frame);

private:
    bool _is_gop = false;
    bool _gop_dropped = false;
    bool _fu_dropped = true;
    bool _in_fu = false;
    uint16_t _last_seq = 0;
    SVACFrame::Ptr _frame;
    DtsGenerator _dts_generator;
};

class SVACRtpEncoder : public RtpCodec {
public:
    using Ptr = std::shared_ptr<SVACRtpEncoder>;

    bool inputFrame(const Frame::Ptr &frame) override;
    void flush() override;

private:
    void insertConfigFrame(uint64_t pts);
    /** RFC3984 STAP-A：聚合多个 NAL（同一 RTP 时间戳） */
    void packRtpStapAMulti(const std::vector<std::pair<const char *, size_t>> &nals, uint64_t pts, bool is_mark, bool gop_pos);
    bool inputFrame_l(const Frame::Ptr &frame, bool is_mark);
    void packRtp(const char *data, size_t len, uint64_t pts, bool is_mark, bool gop_pos);
    void packRtpFu(const char *data, size_t len, uint64_t pts, bool is_mark, bool gop_pos);
    void packRtpStapA(const char *data, size_t len, uint64_t pts, bool is_mark, bool gop_pos);
    void packRtpSingleNalu(const char *data, size_t len, uint64_t pts, bool is_mark, bool gop_pos);
    void packRtpSmallFrame(const char *data, size_t len, uint64_t pts, bool is_mark, bool gop_pos);

private:
    Frame::Ptr _sps;
    Frame::Ptr _pps;
    Frame::Ptr _sec;
    Frame::Ptr _last_frame;
};

} // namespace mediakit

#endif // ZLMEDIAKIT_SVACRTP_H
