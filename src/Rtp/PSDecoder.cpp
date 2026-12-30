/*
 * Copyright (c) 2016-present The ZLMediaKit project authors. All Rights Reserved.
 *
 * This file is part of ZLMediaKit(https://github.com/ZLMediaKit/ZLMediaKit).
 *
 * Use of this source code is governed by MIT-like license that can be found in
 * the LICENSE file in the root of the source tree. All contributing project authors
 * may be found in the AUTHORS file in the root of the source tree.
 */

#if defined(ENABLE_RTPPROXY)

#include "PSDecoder.h"
#include "SvacPsDemuxer.h"
#include "mpeg-ps.h"

using namespace toolkit;

namespace mediakit {

static constexpr size_t kMaxProbeBytes = 1024 * 1024;

PSDecoder::PSDecoder() {
    _ps_demuxer = ps_demuxer_create([](void* param,
                                       int stream,
                                       int codecid,
                                       int flags,
                                       int64_t pts,
                                       int64_t dts,
                                       const void* data,
                                       size_t bytes){
        PSDecoder *thiz = (PSDecoder *)param;
        if(thiz->_on_decode){
            thiz->_on_decode(stream, codecid, flags, pts, dts, data, bytes);
        }
        return 0;
    },this);

    ps_demuxer_notify_t notify = {
            [](void *param, int stream, int codecid, const void *extra, int bytes, int finish) {
                PSDecoder *thiz = (PSDecoder *) param;
                if (thiz->_on_stream) {
                    thiz->_on_stream(stream, codecid, extra, bytes, finish);
                }
            }
    };
    ps_demuxer_set_notify((struct ps_demuxer_t *) _ps_demuxer, &notify, this);
}

PSDecoder::~PSDecoder() {
    delete _svac;
    _svac = nullptr;
    ps_demuxer_destroy((struct ps_demuxer_t*)_ps_demuxer);
}

ssize_t PSDecoder::input(const uint8_t *data, size_t bytes) {
    if (!data || bytes == 0) {
        return static_cast<ssize_t>(bytes);
    }

    switch (_mode) {
        case Mode::Svac:
            if (_svac) {
                _svac->feed(data, bytes);
            }
            break;

        case Mode::Libmpeg:
            feedLibmpeg(data, bytes);
            break;

        case Mode::Probe: {
            _probe_buf.append(reinterpret_cast<const char *>(data), bytes);
            int codec = SvacPsDemuxer::probeVideoCodec(
                    reinterpret_cast<const uint8_t *>(_probe_buf.data()), _probe_buf.size());
            if (codec >= 0) {
                if (codec == 0x80) {
                    startSvac();
                } else {
                    startLibmpeg();
                }
                feedBuffered();
                _probe_buf.clear();
            } else if (_probe_buf.size() >= kMaxProbeBytes) {
                // 长时间没有 PSM，保持原有 libmpeg 行为
                startLibmpeg();
                feedBuffered();
                _probe_buf.clear();
            }
            break;
        }
    }
    return static_cast<ssize_t>(bytes);
}

void PSDecoder::startSvac() {
    _mode = Mode::Svac;
    delete _svac;
    _svac = new SvacPsDemuxer();
    _svac->setOnPacket([this](int stream, int codecid, int flags, int64_t pts, int64_t dts,
                              const uint8_t *data, size_t bytes) {
        if (_on_decode) {
            _on_decode(stream, codecid, flags, pts, dts, data, bytes);
        }
    });
    _svac->setOnStream([this](int stream, int codecid, int finish) {
        if (_on_stream) {
            _on_stream(stream, codecid, nullptr, 0, finish);
        }
    });
}

void PSDecoder::startLibmpeg() {
    _mode = Mode::Libmpeg;
}

void PSDecoder::feedBuffered() {
    if (_probe_buf.empty()) {
        return;
    }
    if (_mode == Mode::Svac) {
        if (_svac) {
            _svac->feed(reinterpret_cast<const uint8_t *>(_probe_buf.data()), _probe_buf.size());
        }
    } else if (_mode == Mode::Libmpeg) {
        feedLibmpeg(reinterpret_cast<const uint8_t *>(_probe_buf.data()), _probe_buf.size());
    }
}

void PSDecoder::feedLibmpeg(const uint8_t *data, size_t bytes) {
    _lib_buf.append(reinterpret_cast<const char *>(data), bytes);
    size_t off = 0;
    while (off < _lib_buf.size()) {
        int ret = ps_demuxer_input(static_cast<struct ps_demuxer_t *>(_ps_demuxer),
                                   reinterpret_cast<const uint8_t *>(_lib_buf.data()) + off,
                                   _lib_buf.size() - off);
        if (ret < 0) {
            _lib_buf.clear();
            return;
        }
        if (ret == 0) {
            break;
        }
        off += static_cast<size_t>(ret);
    }
    if (off > 0) {
        _lib_buf.erase(0, off);
    }
}

const char *PSDecoder::onSearchPacketTail(const char *data, size_t len) {
    // input() 已自行管理探测/解复用缓冲，这里不会再被调用。
    return data + len;
}

}//namespace mediakit
#endif//#if defined(ENABLE_RTPPROXY)
