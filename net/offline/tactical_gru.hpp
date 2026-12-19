// tactical_gru.hpp — W3GR v1: a compact INT8 MLP + GRU tactical policy.
//
// Shape (shared by all four companions):
//     inputs 64 -> Dense 64 (ReLU) -> GRU 64 -> policy 8
//
// The model is one immutable instance; every companion owns an independent GRU hidden state.
// Nothing here allocates during inference. Activations are Q14 (16384 = 1.0), weights are INT8
// (127 = 1.0) and every multiply-accumulate uses an INT32 accumulator. The activation functions
// are table lookups (tactical_gru_lut.hpp), so the Python reference and the console produce the
// same integers.
//
// File layout ("W3GR", version 1, 96-byte header):
//     u32 magic 'W3GR' (0x52473357)
//     u16 version | u16 headerSize | u16 inputs | u16 width | u16 outputs
//     u16 featureLayout | u8 gateOrder | u8 activationBits | u16 reserved
//     u32 weightBytes | u32 biasBytes | u32 checksum | u32 trainSamples
//     u32 featureHash | u32 trainingFlags | u32 createdUnix | u32 reserved
//     u8 encShift | u8 gateShift[3] | u8 outShift | u8 reserved3
//     u8  reserved[40]
// The shifts let the exporter use the full INT8 range for small trained weights: a stored weight
// q represents q / (127 * 2^shift). One shift is shared by the two matrices of each gate so the
// unscaled Q14 bias keeps its meaning.
//     payload: encW i8[64][64], encB i16[64],
//              wx i8[3][64][64], wh i8[3][64][64], gruB i16[3][64],
//              outW i8[8][64], outB i16[8]
//
// Gate order is z, r, n (update, reset, new) and is stored in the header.
//
// W3NN v1 is untouched: it remains the compatibility fallback with its 24-feature contract.
#pragma once

#include <cstddef>
#include <cstdint>

#include "tactical_gru_lut.hpp"

namespace w3n {
namespace offline {

constexpr int kGruInputs = 64;
constexpr int kGruWidth = 64;
constexpr int kGruOutputs = 8;
constexpr int kGruFeatureLayout = 2;      // 1 = the legacy 24 W3NN features, 2 = the 64-feature contract
constexpr int kGruMaxSteps = 1500;        // hard cap on one hidden-state chain (5 min at 5 Hz)
constexpr int kGruHeaderSize = 96;
constexpr uint32_t kGruWeightBytes = (uint32_t)(kGruInputs * kGruWidth) +
                                     (uint32_t)(3 * kGruWidth * kGruWidth) * 2u +
                                     (uint32_t)(kGruOutputs * kGruWidth);
constexpr uint32_t kGruBiasBytes = (uint32_t)(kGruWidth * 2) + (uint32_t)(3 * kGruWidth * 2) +
                                   (uint32_t)(kGruOutputs * 2);

// The fixed-point primitives. Python's w3gr.py implements exactly these expressions.
int32_t gruDiv127(int32_t n);
int16_t gruSigmoid(int32_t q14);
int16_t gruTanh(int32_t q14);

struct GruState {
    int16_t h[kGruWidth] = {};
    uint16_t steps = 0;
};

class TacticalPolicy {
public:
    void clear();
    bool load(const char* path);
    bool loadBuffer(const uint8_t* data, size_t size);
    bool ready() const { return ready_; }
    uint32_t checksum() const { return checksum_; }
    uint16_t version() const { return version_; }
    uint16_t featureLayout() const { return featureLayout_; }
    uint32_t trainSamples() const { return trainSamples_; }
    uint32_t inferences() const { return inferences_; }
    uint32_t resets() const { return resets_; }

    // Independent recurrent state per companion. Out-of-range indices are ignored.
    void resetState(int companion);
    void resetStates();
    uint16_t steps(int companion) const;
    const int16_t* hidden(int companion) const;

    // One decision for one companion. Returns the argmax action, or -1 when the model is not
    // loaded. 'scores' receives the eight Q14 scores, 'margin' the top1-top2 difference (a cheap
    // confidence proxy used before the legal-action mask).
    int infer(int companion, const int8_t in[kGruInputs], int16_t scores[kGruOutputs] = nullptr,
              int32_t* margin = nullptr);

    // Runs the network without touching any companion state (used by golden-vector tests).
    void forward(const int8_t in[kGruInputs], GruState& state, int16_t scores[kGruOutputs]) const;

private:
    int8_t encW_[kGruWidth][kGruInputs] = {};
    int16_t encB_[kGruWidth] = {};
    int8_t wx_[3][kGruWidth][kGruWidth] = {};
    int8_t wh_[3][kGruWidth][kGruWidth] = {};
    int16_t gb_[3][kGruWidth] = {};
    int8_t outW_[kGruOutputs][kGruWidth] = {};
    int16_t outB_[kGruOutputs] = {};

    GruState states_[4];
    bool ready_ = false;
    uint16_t version_ = 0;
    uint16_t featureLayout_ = 0;
    uint32_t checksum_ = 0, trainSamples_ = 0;
    uint32_t inferences_ = 0, resets_ = 0;
    uint8_t encShift_ = 0, gShift_[3] = {}, outShift_ = 0;
};

// Process-wide instance the offline session installs; nullptr = W3NN/Utility AI only.
TacticalPolicy* tacticalPolicy();
void setTacticalPolicy(TacticalPolicy* p);

// FNV-1a used by the W3GR checksum (same function as W3NN).
uint32_t gruChecksum(const uint8_t* data, size_t size);

}  // namespace offline
}  // namespace w3n
