// Line-oriented zstd files: the .jsonl.zst shards of the corpus.
#pragma once
#include <zstd.h>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace terllm {

class ZstdLines {                                          // streaming reader
public:
    explicit ZstdLines(const std::string& path) : f_(fopen(path.c_str(), "rb")), ds_(ZSTD_createDStream()) {
        if (!f_) throw std::runtime_error("cannot open " + path);
        in_.resize(ZSTD_DStreamInSize());
        out_.resize(ZSTD_DStreamOutSize());
    }
    ~ZstdLines() { if (f_) fclose(f_); ZSTD_freeDStream(ds_); }
    ZstdLines(const ZstdLines&) = delete;
    ZstdLines& operator=(const ZstdLines&) = delete;

    bool next(std::string& line) {                         // false at end of file
        for (;;) {
            size_t nl = buf_.find('\n', pos_);
            if (nl != std::string::npos) {
                line.assign(buf_, pos_, nl - pos_);
                pos_ = nl + 1;
                return true;
            }
            if (pos_ > 0) { buf_.erase(0, pos_); pos_ = 0; }
            if (!fill()) {
                if (buf_.empty()) return false;
                line = buf_;
                buf_.clear();
                return true;
            }
        }
    }

private:
    bool fill() {
        for (;;) {
            if (in_pos_ >= in_len_) {
                in_len_ = fread(in_.data(), 1, in_.size(), f_);
                in_pos_ = 0;
                if (in_len_ == 0) return false;
            }
            ZSTD_inBuffer ib{in_.data(), in_len_, in_pos_};
            ZSTD_outBuffer ob{out_.data(), out_.size(), 0};
            size_t rc = ZSTD_decompressStream(ds_, &ob, &ib);
            if (ZSTD_isError(rc)) throw std::runtime_error(ZSTD_getErrorName(rc));
            in_pos_ = ib.pos;
            if (ob.pos > 0) { buf_.append(out_.data(), ob.pos); return true; }
        }
    }
    FILE* f_;
    ZSTD_DStream* ds_;
    std::vector<char> in_, out_;
    size_t in_len_ = 0, in_pos_ = 0;
    std::string buf_;
    size_t pos_ = 0;
};

class ZstdWriter {                                         // streaming writer (level 6, like the Python build)
public:
    explicit ZstdWriter(const std::string& path, int level = 6) : f_(fopen(path.c_str(), "wb")), cs_(ZSTD_createCStream()) {
        if (!f_) throw std::runtime_error("cannot write " + path);
        ZSTD_initCStream(cs_, level);
        out_.resize(ZSTD_CStreamOutSize());
    }
    ~ZstdWriter() { close(); ZSTD_freeCStream(cs_); }
    void write(const std::string& s) {
        ZSTD_inBuffer ib{s.data(), s.size(), 0};
        while (ib.pos < ib.size) {
            ZSTD_outBuffer ob{out_.data(), out_.size(), 0};
            ZSTD_compressStream(cs_, &ob, &ib);
            fwrite(out_.data(), 1, ob.pos, f_);
        }
    }
    long tell() const { return f_ ? ftell(f_) : 0; }      // compressed bytes written so far (the shard rollover test of the Python build)
    void close() {
        if (!f_) return;
        for (;;) {
            ZSTD_outBuffer ob{out_.data(), out_.size(), 0};
            size_t rest = ZSTD_endStream(cs_, &ob);
            fwrite(out_.data(), 1, ob.pos, f_);
            if (rest == 0) break;
        }
        fclose(f_);
        f_ = nullptr;
    }

private:
    FILE* f_;
    ZSTD_CStream* cs_;
    std::vector<char> out_;
};

}  // namespace terllm
