#include "gpu/renderer.hpp"

#include <catch2/catch_test_macros.hpp>

namespace lichii::gpu {
namespace {

struct FakeRenderer final : Renderer {
    std::vector<std::string> commands;
    BufferRange target{};
    ProgramKey program{};
    u32 vertices{};

    std::optional<shader::HostCaps> ShaderCaps(shader::Stage) const override { FAIL(); }
    std::expected<void, std::string> RegisterGraphics(Program, const shader::Translated&,
                                                      const shader::Translated&, u32) override {
        FAIL();
    }
    void Clear(const DrawState& state, const ClearCall& call) override {
        const auto& clear = std::get<ClearColor>(call.value);
        target = state.colors[clear.target].value().image.storage;
        commands.emplace_back("clear");
    }
    void Draw(const DrawState& state, const DrawCall& call) override {
        CHECK(state.colors.front()->image.storage == target);
        program = state.bindings.program.key;
        vertices = std::get<Direct>(call.arguments).count;
        commands.emplace_back("draw");
    }
    void Present(const PresentCall& call) override {
        CHECK(call.image.storage == target);
        commands.emplace_back("present");
    }
    void Submit(Submission) override { commands.emplace_back("submit"); }
    void Dispatch(const DispatchState&) override { FAIL(); }
    void Copy(const CopyCall&) override { FAIL(); }
    void Barrier(Submission, BarrierKind) override { FAIL(); }
    void Wait(Submission, SyncpointId, u64) override { FAIL(); }
    void Signal(Submission, SyncpointId, u64) override { FAIL(); }
    void Map(PoolId, GuestRange) override { FAIL(); }
    void LandWrites(GuestRange) override { FAIL(); }
    void WillRead(GuestRange) override { FAIL(); }
    void Unmap(GuestRange) override { FAIL(); }
    std::expected<Capture, std::string> CaptureFrame(CaptureKind) override {
        return std::unexpected("no pixel data");
    }
    void RejectShader(ShaderHash, bool) override { FAIL(); }
};

TEST_CASE("A feedback layout belongs to the shader but capture belongs to one draw") {
    shader::PipelineFacts facts;
    CHECK_FALSE(facts.feedback);
    CHECK(shader::HostCaps{}.max_feedback_stride == 0);
    facts.feedback = shader::FeedbackLayout{12, {28, 29, 159}};
    auto reordered = facts;
    std::swap(reordered.feedback->slots[0], reordered.feedback->slots[1]);
    CHECK(reordered != facts);
    auto padded = facts;
    padded.feedback->stride = 16;
    CHECK(padded != facts);

    DrawState draw{};
    CHECK_FALSE(draw.feedback);
    const BufferRange output{PoolId{5}, 64, 1024, 8}, counter{PoolId{7}, 4, 4, 13};
    draw.feedback = FeedbackTarget{output, counter};
    const auto active = draw;
    draw.feedback.reset();
    REQUIRE(active.feedback);
    CHECK(active.feedback->output == output);
    CHECK(active.feedback->counter == counter);
}

TEST_CASE("Patch size belongs to the draw and patch registration requires renderer support") {
    DrawState state{};
    CHECK(state.patch_control_points == 0);
    state.patch_control_points = 4;
    const auto draw = state;
    state.patch_control_points = 3;
    CHECK(draw.patch_control_points == 4);

    FakeRenderer renderer;
    const auto result = renderer.RegisterPatches({}, {}, {}, {}, 128);
    REQUIRE_FALSE(result);
    CHECK(result.error() == "tessellation unavailable");
}

TEST_CASE("A renderer without ordered queries distinguishes absence from zero") {
    FakeRenderer renderer;
    CHECK_FALSE(renderer.SamplesPassed(QueueId{1}));
    CHECK_FALSE(renderer.TimestampNanoseconds());
}

TEST_CASE("Existing copy calls preserve their filter and default to packed, unmirrored rows") {
    const BufferRange buffer{PoolId{5}, 64, 1024, 1};
    const ImageRegion image{{buffer, Format::Rgba8Unorm, {16, 16}, Linear{64}}, {0, 0, 16, 16}};
    const CopyCall packed{{}, image, buffer};
    const CopyCall filtered{{}, image, image, true};
    CHECK_FALSE(packed.linear_filter);
    CHECK(filtered.linear_filter);
    for (const auto& copy : {packed, filtered}) {
        CHECK(copy.buffer_row_stride == 0);
        CHECK_FALSE(copy.mirror_x);
        CHECK_FALSE(copy.mirror_y);
    }
}

void RenderTriangle(Renderer& renderer, const ImageView& image) {
    const std::array colors{std::optional{ColorTarget{image}}};
    DrawState state{.submission = {QueueId{2}, SubmissionId{7}}, .colors = colors};
    renderer.Clear(state, {.value = ClearColor{0, std::array{0.f, 0.f, 0.f, 1.f}}});
    state.bindings.program.key = ProgramKey{17};
    renderer.Draw(state, {Topology::Triangles, Direct{3}});
    renderer.Submit(state.submission);
    renderer.Present({state.submission, DisplayId{1}, image, {0, 0, 16, 16}});
}

TEST_CASE("A frontend can clear, draw and present the same pool-backed surface") {
    const ImageView target{{PoolId{5}, 64, 1024, 1}, Format::Rgba8Unorm, {16, 16}, Linear{64}};
    FakeRenderer renderer;
    RenderTriangle(renderer, target);
    CHECK(renderer.commands == std::vector<std::string>{"clear", "draw", "submit", "present"});
    CHECK(renderer.target == target.storage);
    CHECK(renderer.program == ProgramKey{17});
    CHECK(renderer.vertices == 3);
}

} // namespace
} // namespace lichii::gpu
