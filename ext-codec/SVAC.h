/*
 * Copyright (c) 2016-present The ZLMediaKit project authors. All Rights Reserved.
 *
 * GB/T 25724 (SVAC): NAL header uses 4-bit nal_unit_type in bits 5..2 of first RBSP byte
 * (after Annex B start code), not H.264's low 5 bits.
 */
#ifndef ZLMEDIAKIT_SVAC_H
#define ZLMEDIAKIT_SVAC_H

#include <vector>
#include "Extension/Frame.h"
#include "Extension/Track.h"
#include "H264.h"

namespace mediakit {

/** SVAC nal_unit_type per GB/T 25724—2017 Table 30 (first RBSP byte, high bit first). */
#define SVAC_NAL_TYPE(v) (((uint8_t)(v) >> 2) & 0x0F)

template <typename Parent>
class SVACFrameHelper : public Parent {
public:
    enum {
        NAL_NONIDR_TILE = 1,
        NAL_IDR_TILE = 2,
        NAL_SVC_NONIDR = 3,
        NAL_SVC_IDR = 4,
        NAL_SURVEILLANCE_EXT = 5,
        NAL_SEI = 6,
        NAL_SPS = 7,
        NAL_PPS = 8,
        NAL_SEC = 9,
        NAL_AUTH = 10,
        NAL_END_STREAM = 11,
        NAL_SVC_PPS = 15,
    };

    template <typename... ARGS>
    SVACFrameHelper(ARGS &&...args) : Parent(std::forward<ARGS>(args)...) { this->_codec_id = CodecSVACV; }

    bool keyFrame() const override {
        if (this->size() <= this->prefixSize()) {
            return false;
        }
        auto nal_ptr = (const uint8_t *)this->data() + this->prefixSize();
        auto t = SVAC_NAL_TYPE(*nal_ptr);
        return (t == NAL_IDR_TILE || t == NAL_SVC_IDR) && decodeAble();
    }

    bool configFrame() const override {
        if (this->size() <= this->prefixSize()) {
            return false;
        }
        auto nal_ptr = (const uint8_t *)this->data() + this->prefixSize();
        switch (SVAC_NAL_TYPE(*nal_ptr)) {
            case NAL_SPS:
            case NAL_PPS:
            case NAL_SEC:
            case NAL_SVC_PPS: return true;
            default: return false;
        }
    }

    bool dropAble() const override {
        if (this->size() <= this->prefixSize()) {
            return false;
        }
        auto nal_ptr = (const uint8_t *)this->data() + this->prefixSize();
        switch (SVAC_NAL_TYPE(*nal_ptr)) {
            case NAL_SEI:
            case NAL_END_STREAM: return true;
            default: return false;
        }
    }

    bool decodeAble() const override {
        if (this->size() <= this->prefixSize()) {
            return false;
        }
        auto nal_ptr = (const uint8_t *)this->data() + this->prefixSize();
        auto t = SVAC_NAL_TYPE(*nal_ptr);
        return t >= NAL_NONIDR_TILE && t <= NAL_SVC_IDR;
    }
};

using SVACFrame = SVACFrameHelper<FrameImp>;
using SVACFrameNoCacheAble = SVACFrameHelper<FrameFromPtr>;

class SVACTrack : public VideoTrack {
public:
    using Ptr = std::shared_ptr<SVACTrack>;

    SVACTrack() = default;

    CodecId getCodecId() const override { return CodecSVACV; }
    int getVideoWidth() const override { return _width; }
    int getVideoHeight() const override { return _height; }
    float getVideoFps() const override { return _fps; }
    bool ready() const override { return !_sps.empty() && !_pps.empty(); }
    bool update() override;

    bool inputFrame(const Frame::Ptr &frame) override;
    void setExtraData(const uint8_t *data, size_t bytes) override;

    toolkit::Buffer::Ptr getExtraData() const override;

    std::vector<Frame::Ptr> getConfigFrames() const override;

    Track::Ptr clone() const override;
    Sdp::Ptr getSdp(uint8_t payload_type) const override;

private:
    bool inputFrame_l(const Frame::Ptr &frame);
    bool latestIsConfigFrame() const;
    void insertConfigFrame(const Frame::Ptr &frame);

private:
    int _width = 0;
    int _height = 0;
    float _fps = 0.f;
    std::string _sps;
    std::string _pps;
    std::string _sec;
    bool _latest_is_sps = false;
    bool _latest_is_pps = false;
    bool _latest_is_sec = false;
};

template <typename FrameType>
inline Frame::Ptr svacCreateConfigFrame(const std::string &data, uint64_t dts, int index) {
    auto frame = FrameImp::create<FrameType>();
    frame->_prefix_size = 4;
    frame->_buffer.assign("\x00\x00\x00\x01", 4);
    frame->_buffer.append(data);
    frame->_dts = dts;
    frame->setIndex(index);
    return frame;
}

} // namespace mediakit

#endif // ZLMEDIAKIT_SVAC_H
