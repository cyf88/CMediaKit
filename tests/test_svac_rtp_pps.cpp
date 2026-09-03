/*
 * Copyright (c) 2016-present The ZLMediaKit project authors. All Rights Reserved.
 *
 * SVAC PPS 是按帧变化的（frame_num）。非低延迟下一帧延迟打包时，
 * 新 PPS 不得覆盖仍属于上一幅图的缓存，否则第一个 P 会带上 PPS=02 而丢掉 01。
 */

#include "Common/config.h"
#include "Extension/Frame.h"
#include "Rtsp/RtspMuxer.h"
#include "Util/logger.h"
#include "SVAC.h"
#include "SVACRtp.h"

#include <cstdint>
#include <iostream>
#include <vector>

using namespace std;
using namespace toolkit;
using namespace mediakit;

namespace {

uint8_t nalType(uint8_t hdr) {
    return (hdr >> 2) & 0x0F;
}

Frame::Ptr makeSvacNal(uint8_t hdr, uint64_t pts, const std::vector<uint8_t> &rbsp_after_hdr) {
    auto frame = FrameImp::create<SVACFrame>();
    frame->_prefix_size = 4;
    frame->_dts = pts;
    frame->_pts = pts;
    frame->_buffer.assign("\x00\x00\x00\x01", 4);
    frame->_buffer.push_back((char)hdr);
    frame->_buffer.append((char *)rbsp_after_hdr.data(), rbsp_after_hdr.size());
    return frame;
}

Frame::Ptr makePps(uint8_t frame_num, uint64_t pts) {
    return makeSvacNal(0xe0, pts, { frame_num, 0xcf, 0xa0, 0x02, 0x08, 0x10, 0x41, 0x11 });
}

void unpackPayload(const uint8_t *payload, size_t size, vector<vector<uint8_t>> &nals) {
    if (!payload || size == 0) {
        return;
    }
    const int pack = payload[0] & 0x1F;
    if (pack == 24) {
        const uint8_t *ptr = payload + 1;
        const uint8_t *end = payload + size;
        while (ptr + 2 < end) {
            uint16_t len = (uint16_t)((ptr[0] << 8) | ptr[1]);
            ptr += 2;
            if (!len || ptr + len > end) {
                break;
            }
            nals.emplace_back(ptr, ptr + len);
            ptr += len;
        }
        return;
    }
    if (pack == 28) {
        return;
    }
    nals.emplace_back(payload, payload + size);
}

vector<uint8_t> ppsFrameNumsBeforeVcl(const vector<vector<uint8_t>> &nals) {
    vector<uint8_t> fns;
    uint8_t pending = 0xFF;
    bool have_pps = false;
    for (auto &nal : nals) {
        if (nal.empty()) {
            continue;
        }
        auto t = nalType(nal[0]);
        if (t == SVACFrame::NAL_PPS) {
            pending = nal.size() > 1 ? nal[1] : 0xFF;
            have_pps = true;
            continue;
        }
        if (t >= SVACFrame::NAL_NONIDR_TILE && t <= SVACFrame::NAL_SVC_IDR && have_pps) {
            fns.push_back(pending);
            have_pps = false;
        }
    }
    return fns;
}

} // namespace

int main() {
    Logger::Instance().add(std::make_shared<ConsoleChannel>());

    auto track = std::make_shared<SVACTrack>();
    auto encoder = std::make_shared<SVACRtpEncoder>();
    encoder->setRtpInfo(1, 1400, 90000, 96);

    vector<RtpPacket::Ptr> pkts;
    auto ring = std::make_shared<RtpRing::RingType>();
    ring->setDelegate(std::make_shared<RingDelegateHelper>([&](RtpPacket::Ptr in, bool) { pkts.push_back(std::move(in)); }));
    encoder->setRtpRing(ring);
    track->addDelegate(encoder);

    uint64_t pts = 0;
    track->inputFrame(makeSvacNal(0xdc, pts, { 0x11, 0x00, 0x82, 0x7f }));
    track->inputFrame(makePps(0, pts));
    track->inputFrame(makeSvacNal(0xe4, pts, { 0xc7, 0x10, 0xfa, 0xf1 }));
    track->inputFrame(makeSvacNal(0xcb, pts, std::vector<uint8_t>(32, 0x11)));
    track->inputFrame(makeSvacNal(0xa8, pts, std::vector<uint8_t>(8, 0x57)));

    pts = 40;
    track->inputFrame(makePps(1, pts));
    track->inputFrame(makeSvacNal(0xe4, pts, { 0xc7, 0x10, 0xfa, 0xf1 }));
    track->inputFrame(makeSvacNal(0xc6, pts, std::vector<uint8_t>(32, 0x22)));

    // 新 PPS 不得立刻 flush 上一幅图（否则大帧 FU 会突发打满发送队列）
    const size_t pkts_before_pps2 = pkts.size();
    pts = 80;
    track->inputFrame(makePps(2, pts));
    if (pkts.size() != pkts_before_pps2) {
        cerr << "FAIL: incoming PPS must not flush previous VCL (would burst FU packets)" << endl;
        return 1;
    }
    track->inputFrame(makeSvacNal(0xe4, pts, { 0xc7, 0x10, 0xfa, 0xf1 }));
    track->inputFrame(makeSvacNal(0xc6, pts, std::vector<uint8_t>(32, 0x33)));
    encoder->flush();

    vector<vector<uint8_t>> nals;
    for (auto &rtp : pkts) {
        unpackPayload(rtp->getPayload(), rtp->getPayloadSize(), nals);
    }
    auto fns = ppsFrameNumsBeforeVcl(nals);

    cout << "RTP packets=" << pkts.size() << " NALs=" << nals.size() << " PPS-before-VCL=";
    for (size_t i = 0; i < fns.size(); ++i) {
        cout << (i ? "," : "") << (int)fns[i];
    }
    cout << endl;

    if (fns.size() < 2) {
        cerr << "FAIL: expected I then P, got " << fns.size() << " pictures with PPS" << endl;
        return 1;
    }
    if (fns[0] != 0) {
        cerr << "FAIL: I-frame PPS frame_num=" << (int)fns[0] << " want 0" << endl;
        return 1;
    }
    if (fns[1] != 1) {
        cerr << "FAIL: first P PPS frame_num=" << (int)fns[1] << " want 1 (got next-picture PPS?)" << endl;
        return 1;
    }
    cout << "PASS" << endl;
    return 0;
}
