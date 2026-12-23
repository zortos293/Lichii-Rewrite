#pragma once

#include "gpu/draw_state/draw_state.hpp"
#include "gpu/shader/translator.hpp"

#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace lichii::gpu {

enum class BarrierKind : u8 { Order, Buffers, Images, All };
enum class CaptureKind : u8 { Screenshot, Frame, Trace };

struct Capture {
    std::string media_type;
    std::vector<std::byte> bytes;
};

class Renderer {
public:
    virtual ~Renderer() = default;

    virtual void Map(PoolId pool, GuestRange range) = 0;
    virtual void LandWrites(GuestRange range) = 0;
    virtual void WillRead(GuestRange range) = 0;
    virtual void Unmap(GuestRange range) = 0;

    [[nodiscard]] virtual std::optional<shader::HostCaps> ShaderCaps(shader::Stage stage) const = 0;
    [[nodiscard]] virtual std::expected<void, std::string>
    RegisterGraphics(Program program, const shader::Translated& vertex, const shader::Translated& fragment,
                     u32 push_bytes) = 0;
    [[nodiscard]] virtual std::expected<void, std::string> RegisterPatches(Program, const shader::Translated&,
                                                                           const shader::Translated&,
                                                                           const shader::Translated&, u32) {
        return std::unexpected("tessellation unavailable");
    }

    virtual void Draw(const DrawState& state, const DrawCall& call) = 0;
    virtual void Dispatch(const DispatchState& state) = 0;
    virtual void Clear(const DrawState& state, const ClearCall& call) = 0;
    virtual void Copy(const CopyCall& call) = 0;
    virtual void Barrier(Submission submission, BarrierKind kind) = 0;
    virtual void Wait(Submission submission, SyncpointId point, u64 value) = 0;
    virtual void Signal(Submission submission, SyncpointId point, u64 value) = 0;
    virtual void Submit(Submission submission) = 0;
    virtual void Present(const PresentCall& call) = 0;

    [[nodiscard]] virtual std::optional<u64> SamplesPassed(QueueId) { return {}; }
    [[nodiscard]] virtual std::optional<u64> TimestampNanoseconds() { return {}; }

    virtual std::expected<Capture, std::string> CaptureFrame(CaptureKind kind) = 0;
    virtual void RejectShader(ShaderHash shader, bool reject) = 0;
};

} // namespace lichii::gpu
