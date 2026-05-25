/*
 * Copyright (c) 2016-present The ZLMediaKit project authors. All Rights Reserved.
 *
 * SVAC (GB/T 25724) PS ingest, forward, RTSP: Annex B ES + RTP passthrough + track/SDP.
 */

#include "SVAC.h"
#include "SVACRtp.h"
#include "Extension/CommonRtmp.h"
#include "Extension/Factory.h"
#include "Util/logger.h"

using namespace std;
using namespace toolkit;

namespace mediakit {

bool SVACTrack::latestIsConfigFrame() const {
    return _latest_is_sps || _latest_is_pps || _latest_is_sec;
}

void SVACTrack::insertConfigFrame(const Frame::Ptr &frame) {
    if (!_sps.empty()) {
        VideoTrack::inputFrame(svacCreateConfigFrame<SVACFrame>(_sps, frame->dts(), frame->getIndex()));
    }
    if (!_pps.empty()) {
        VideoTrack::inputFrame(svacCreateConfigFrame<SVACFrame>(_pps, frame->dts(), frame->getIndex()));
    }
    if (!_sec.empty()) {
        VideoTrack::inputFrame(svacCreateConfigFrame<SVACFrame>(_sec, frame->dts(), frame->getIndex()));
    }
}

bool SVACTrack::inputFrame_l(const Frame::Ptr &frame) {
    if (frame->size() <= frame->prefixSize()) {
        return false;
    }
    int type = SVAC_NAL_TYPE(frame->data()[frame->prefixSize()]);
    bool ret = true;

    switch (type) {
        case SVACFrame::NAL_SPS: {
            _sps.assign(frame->data() + frame->prefixSize(), frame->size() - frame->prefixSize());
            _latest_is_sps = true;
            ret = VideoTrack::inputFrame(frame);
            break;
        }
        case SVACFrame::NAL_PPS: {
            _pps.assign(frame->data() + frame->prefixSize(), frame->size() - frame->prefixSize());
            _latest_is_pps = true;
            ret = VideoTrack::inputFrame(frame);
            break;
        }
        case SVACFrame::NAL_SEC: {
            _sec.assign(frame->data() + frame->prefixSize(), frame->size() - frame->prefixSize());
            _latest_is_sec = true;
            ret = VideoTrack::inputFrame(frame);
            break;
        }
        default:
            if (latestIsConfigFrame() && !frame->dropAble()) {
                if (!frame->keyFrame()) {
                    const_cast<Frame::Ptr &>(frame) = std::make_shared<FrameCacheAble>(frame, true);
                }
            }
            if (frame->keyFrame() && !latestIsConfigFrame()) {
                insertConfigFrame(frame);
            }
            if (!frame->dropAble()) {
                _latest_is_pps = false;
                _latest_is_sps = false;
                _latest_is_sec = false;
            }
            ret = VideoTrack::inputFrame(frame);
            break;
    }
    return ret;
}

bool SVACTrack::inputFrame(const Frame::Ptr &frame) {
    if (frame->getCodecId() != CodecSVACV) {
        return false;
    }
    if (frame->size() <= frame->prefixSize()) {
        return false;
    }
    using SVACFrameInternal = FrameInternal<SVACFrameNoCacheAble>;
    int type = SVAC_NAL_TYPE(frame->data()[frame->prefixSize()]);
    if ((type == SVACFrame::NAL_NONIDR_TILE || type == SVACFrame::NAL_IDR_TILE || type == SVACFrame::NAL_SVC_NONIDR
         || type == SVACFrame::NAL_SVC_IDR)
        && ready()) {
        return inputFrame_l(frame);
    }
    bool ret = false;
    splitH264(frame->data(), frame->size(), frame->prefixSize(),
              [&](const char *ptr, size_t len, size_t prefix) {
                  SVACFrameInternal::Ptr sub = std::make_shared<SVACFrameInternal>(frame, (char *)ptr, len, prefix);
                  if (inputFrame_l(sub)) {
                      ret = true;
                  }
              });
    return ret;
}

void SVACTrack::setExtraData(const uint8_t *data, size_t bytes) {
    splitH264((char *)data, bytes, prefixSize((char *)data, bytes),
              [&](const char *ptr, size_t len, size_t prefix) {
                  inputFrame_l(std::make_shared<SVACFrameNoCacheAble>((char *)ptr, len, 0, 0, prefix));
              });
}

vector<Frame::Ptr> SVACTrack::getConfigFrames() const {
    if (!ready()) {
        return {};
    }
    vector<Frame::Ptr> out;
    out.emplace_back(svacCreateConfigFrame<SVACFrame>(_sps, 0, getIndex()));
    out.emplace_back(svacCreateConfigFrame<SVACFrame>(_pps, 0, getIndex()));
    if (!_sec.empty()) {
        out.emplace_back(svacCreateConfigFrame<SVACFrame>(_sec, 0, getIndex()));
    }
    return out;
}

Track::Ptr SVACTrack::clone() const {
    return std::make_shared<SVACTrack>(*this);
}

Sdp::Ptr SVACTrack::getSdp(uint8_t payload_type) const {
    return std::make_shared<DefaultSdp>(payload_type, *this);
}

namespace {

CodecId getCodec() {
    return CodecSVACV;
}

Track::Ptr getTrackByCodecId(int sample_rate, int channels, int sample_bit) {
    return std::make_shared<SVACTrack>();
}

Track::Ptr getTrackBySdp(const SdpTrack::Ptr &track) {
    (void)track;
    return std::make_shared<SVACTrack>();
}

RtpCodec::Ptr getRtpEncoderByCodecId(uint8_t pt) {
    (void)pt;
    return std::make_shared<SVACRtpEncoder>();
}

RtpCodec::Ptr getRtpDecoderByCodecId() {
    return std::make_shared<SVACRtpDecoder>();
}

RtmpCodec::Ptr getRtmpEncoderByTrack(const Track::Ptr &track) {
    auto amf = Factory::getAmfByCodecId(track->getCodecId());
    return amf ? std::make_shared<CommonRtmpEncoder>(track) : nullptr;
}

RtmpCodec::Ptr getRtmpDecoderByTrack(const Track::Ptr &track) {
    return std::make_shared<CommonRtmpDecoder>(track);
}

Frame::Ptr getFrameFromPtr(const char *data, size_t bytes, uint64_t dts, uint64_t pts) {
    return std::make_shared<SVACFrameNoCacheAble>((char *)data, bytes, dts, pts, prefixSize(data, bytes));
}

} // namespace

CodecPlugin svac_plugin = { getCodec,
                            getTrackByCodecId,
                            getTrackBySdp,
                            getRtpEncoderByCodecId,
                            getRtpDecoderByCodecId,
                            getRtmpEncoderByTrack,
                            getRtmpDecoderByTrack,
                            getFrameFromPtr };

} // namespace mediakit
