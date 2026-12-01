// Host tests for the classifier's features and model evaluation (classifier/features.h,
// classifier/model_eval.h, common/model.h).
//
//   model_parity_test                             run the built-in tests
//   model_parity_test --dump <file.emg> <samples> every window of every segment of <samples>
//                                                 frames, for tests/test_model_parity.py
//
// --dump prints one line per window: segment, start, end (frames from the segment start, end
// exclusive, from emg::boundary()), CRC-32 of the window's bytes, the features (%.17g), the
// scores (%.9g) and the class.
//
// Prints one line per failed expectation and exits 1; on success prints the count.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../classifier/features.h"
#include "../classifier/model_eval.h"
#include "../common/emg_stream.h"
#include "../common/model.h"
#include "../emg-resmgr/replay.h"

using namespace steadyhand;

namespace {

int checks = 0;
int failures = 0;

void expect(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAIL %s\n", what.c_str());
    }
}

bool near(double a, double b) { return std::fabs(a - b) <= 1e-12 * (1.0 + std::fabs(b)); }

// CRC-32 (IEEE, as zlib.crc32) of the bytes as they lie in memory. The host and the target
// are little-endian, so these are the bytes of the file.
std::uint32_t crc32(const void* data, std::size_t n) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void featureTests() {
    {
        const std::int16_t flat[6] = {7, 7, 7, 7, 7, 7};
        double f[5];
        classifier::windowFeatures(flat, 6, 1, f);
        expect(f[0] == 0 && f[1] == 0 && f[2] == 0 && f[3] == 0 && f[4] == 0, "features: a flat window gives zeros");
    }
    {
        // +100, -100, +100, -100: mean 0, three crossings, two slope sign changes.
        const std::int16_t w[4] = {100, -100, 100, -100};
        double f[5];
        classifier::windowFeatures(w, 4, 1, f);
        expect(near(f[0], 100) && near(f[1], 100), "features: RMS and MAV of a square wave");
        expect(f[2] == 3.0 / 4 && f[4] == 2.0 / 4, "features: crossings and slope changes over the length");
        expect(near(f[3], 600.0 / 4), "features: waveform length over the length");
    }
    {
        // Steps of 19 counts are under the deadband, steps of 20 are not.
        const std::int16_t under[4] = {9, -10, 9, -10};
        const std::int16_t at[4] = {10, -10, 10, -10};
        double f[5];
        classifier::windowFeatures(under, 4, 1, f);
        expect(f[2] == 0 && f[4] == 0, "features: steps under the deadband are not counted");
        classifier::windowFeatures(at, 4, 1, f);
        expect(f[2] == 3.0 / 4 && f[4] == 2.0 / 4, "features: steps at the deadband are counted");
    }
    {
        // Two channels, interleaved: channel 0 flat, channel 1 the square wave. Channel-major.
        const std::int16_t w[8] = {5, 100, 5, -100, 5, 100, 5, -100};
        double f[10];
        classifier::windowFeatures(w, 4, 2, f);
        expect(f[0] == 0 && f[3] == 0, "features: channel 0 comes first");
        expect(near(f[5], 100) && f[7] == 3.0 / 4, "features: channel 1 follows");
    }
    {
        // The mean is removed: an offset changes nothing.
        const std::int16_t a[5] = {0, 40, -30, 25, -35};
        std::int16_t b[5];
        for (int i = 0; i < 5; ++i) b[i] = static_cast<std::int16_t>(a[i] + 1000);
        double fa[5], fb[5];
        classifier::windowFeatures(a, 5, 1, fa);
        classifier::windowFeatures(b, 5, 1, fb);
        bool same = true;
        for (int i = 0; i < 5; ++i) same = same && near(fa[i], fb[i]);
        expect(same, "features: an offset changes nothing");
    }
}

void modelTests() {
    expect(model::kFeatures == 40 && model::kClasses == 6, "model: 40 features, 6 classes");
    expect(std::strcmp(model::kClassNames[model::kClasses - 1], "wrist extension") == 0, "model: wrist extension is last");
    expect(std::strlen(model::kWeightsSha256) == 64, "model: hash is 64 hex digits");

    // Features equal to exp(mean) - 1 (log features) or the mean (the others) preprocess to 0.
    double f[model::kFeatures];
    for (std::size_t i = 0; i < model::kFeatures; ++i)
        f[i] = model::kLogFeature[i % model::kFeaturesPerChannel] ? std::expm1(model::kMean[i]) : model::kMean[i];
    float x[model::kFeatures];
    classifier::preprocess(f, x);
    bool zero = true;
    for (float v : x) zero = zero && std::fabs(v) < 1e-5f;
    expect(zero, "preprocess: the training mean maps to zero");

    float s[model::kClasses];
    classifier::scores(f, s);
    float sum = 0;
    bool inRange = true;
    for (float v : s) {
        sum += v;
        inRange = inRange && v >= 0.0f && v <= 1.0f;
    }
    expect(inRange && std::fabs(sum - 1.0f) < 1e-6f, "scores: each in [0, 1], sum 1");

    const float tie[model::kClasses] = {0.1f, 0.3f, 0.3f, 0.1f, 0.1f, 0.1f};
    expect(classifier::bestClass(tie) == 1, "bestClass: the first of two equal scores");
    expect(classifier::bestClass(s) < model::kClasses, "bestClass: a class of the model");
}

int dump(const char* path, const char* segmentArg) {
    emg::FileHeader header;
    std::vector<std::int16_t> samples;
    const std::string err = emg::loadFile(path, header, samples);
    if (!err.empty()) {
        fprintf(stderr, "%s: %s\n", path, err.c_str());
        return 2;
    }
    char* end = nullptr;
    const unsigned long long segment = strtoull(segmentArg, &end, 10);
    if (*end != '\0' || segment == 0 || header.nSamples % segment != 0) {
        fprintf(stderr, "segment length %s does not divide the file's %llu frames\n", segmentArg,
                static_cast<unsigned long long>(header.nSamples));
        return 2;
    }
    if (header.nChannels != model::kChannels) {
        fprintf(stderr, "%u channels in the file, the model takes %u\n", header.nChannels, model::kChannels);
        return 2;
    }
    printf("sample_rate_hz %u\n", header.rate);
    printf("n_samples %llu\n", static_cast<unsigned long long>(header.nSamples));
    double features[model::kFeatures];
    float classScores[model::kClasses];
    for (std::uint64_t s = 0; s < header.nSamples / segment; ++s) {
        for (std::uint64_t k = emg::kHopsPerWindow; emg::boundary(k, header.rate) <= segment; ++k) {
            const std::uint64_t a = emg::boundary(k - emg::kHopsPerWindow, header.rate);
            const std::uint64_t b = emg::boundary(k, header.rate);
            const std::int16_t* first = samples.data() + (s * segment + a) * header.nChannels;
            classifier::windowFeatures(first, b - a, header.nChannels, features);
            classifier::scores(features, classScores);
            printf("window %llu %llu %llu %u", static_cast<unsigned long long>(s), static_cast<unsigned long long>(a),
                   static_cast<unsigned long long>(b),
                   crc32(first, (b - a) * header.nChannels * sizeof(std::int16_t)));
            for (double v : features) printf(" %.17g", v);
            for (float v : classScores) printf(" %.9g", static_cast<double>(v));
            printf(" %u\n", classifier::bestClass(classScores));
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "--dump") == 0) return dump(argv[2], argv[3]);
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--dump <file.emg> <segment samples>]\n", argv[0]);
        return 2;
    }
    featureTests();
    modelTests();
    if (failures != 0) {
        printf("%d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("model parity (built-in): %d checks passed\n", checks);
    return 0;
}
