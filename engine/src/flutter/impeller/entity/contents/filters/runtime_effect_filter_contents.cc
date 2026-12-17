// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "impeller/entity/contents/filters/runtime_effect_filter_contents.h"

#include <cmath>
#include <cstring>
#include <optional>

#include "impeller/base/validation.h"
#include "impeller/entity/contents/anonymous_contents.h"
#include "impeller/entity/contents/runtime_effect_contents.h"
#include "impeller/entity/contents/texture_contents.h"
#include "impeller/geometry/point.h"
#include "impeller/geometry/size.h"

namespace impeller {

extern thread_local bool g_blur_keeps_whole_input_grid;

namespace {

// A shader opts in to a clipped input by setting the two floats after its
// size uniform to this value. The engine then rasterizes only the clipped
// part of its input and writes that part's origin there, in the coordinates
// FlutterFragCoord() would have without the opt-in. Engines without this
// patch leave the value as it is, so the shader can tell the two apart.
constexpr float kClippedInputSentinel = -1.0e9f;

// Input rasterized around the clip. A shader may sample a little outside
// the pixels it draws (the nav bar dots read the backdrop at each dot's
// centre, which can lie just past the clip for a dot cut by the edge).
constexpr Scalar kClippedInputSampleMargin = 24.0f;

// Input blurred around that, so that a blur below the shader sees all the
// content its kernel and the final bilinear lookup touch at the margin.
constexpr Scalar kClippedInputBlurMargin = kClippedInputSampleMargin + 16.0f;

bool WantsClippedInput(const std::shared_ptr<std::vector<uint8_t>>& uniforms) {
  if (!uniforms || uniforms->size() < 4 * sizeof(float)) {
    return false;
  }
  float marker[2];
  memcpy(marker, uniforms->data() + 2 * sizeof(float), sizeof(marker));
  return marker[0] == kClippedInputSentinel &&
         marker[1] == kClippedInputSentinel;
}

// A second, independent opt-in. The shader can consume the native blur
// texture with linear sampling, and account for its texel size in local
// coordinates. Older engines leave this pair untouched (one pixel per texel).
constexpr float kDirectInputSentinel = -2.0e9f;

bool CanSampleDirectly(const std::vector<uint8_t>& uniforms,
                       const Snapshot& input,
                       const Rect& input_bounds,
                       const Rect& output) {
  if (uniforms.size() < 6 * sizeof(float)) {
    return false;
  }
  float marker[2];
  memcpy(marker, uniforms.data() + 4 * sizeof(float), sizeof(marker));
  const auto& t = input.transform;
  const auto& sampler = input.sampler_descriptor;
  return marker[0] == kDirectInputSentinel &&
         marker[1] == kDirectInputSentinel &&
         input.needs_rasterization_for_runtime_effects &&
         input.opacity == 1.0f && t.IsFinite() && t.IsTranslationScaleOnly() &&
         t.m[0] >= 1.0f && t.m[5] >= 1.0f &&
         sampler.min_filter == MinMagFilter::kLinear &&
         sampler.mag_filter == MinMagFilter::kLinear &&
         sampler.width_address_mode == SamplerAddressMode::kClampToEdge &&
         sampler.height_address_mode == SamplerAddressMode::kClampToEdge &&
         !output.IsEmpty() && input_bounds.Contains(output);
}

}  // namespace

void RuntimeEffectFilterContents::SetRuntimeStage(
    std::shared_ptr<RuntimeStage> runtime_stage) {
  runtime_stage_ = std::move(runtime_stage);
}

void RuntimeEffectFilterContents::SetUniforms(
    std::shared_ptr<std::vector<uint8_t>> uniforms) {
  uniforms_ = std::move(uniforms);
}

void RuntimeEffectFilterContents::SetTextureInputs(
    std::vector<RuntimeEffectContents::TextureInput> texture_inputs) {
  texture_inputs_ = std::move(texture_inputs);
}

// |FilterContents|
std::optional<Entity> RuntimeEffectFilterContents::RenderFilter(
    const FilterInput::Vector& inputs,
    const ContentContext& renderer,
    const Entity& entity,
    const Matrix& effect_transform,
    const Rect& coverage,
    const std::optional<Rect>& coverage_hint) const {
  if (inputs.empty()) {
    return std::nullopt;
  }

  // With the opt-in, only the part of the input under the clip is rendered
  // (plus a margin for a blur below), instead of its whole extent: for a
  // backdrop that is the whole screen. See flutter/flutter#194832.
  const bool clipped_input =
      coverage_hint.has_value() && WantsClippedInput(uniforms_);
  std::optional<Rect> input_limit;
  if (clipped_input) {
    input_limit = coverage_hint->Expand(kClippedInputBlurMargin);
  }
  const bool previous_grid = g_blur_keeps_whole_input_grid;
  g_blur_keeps_whole_input_grid = clipped_input;
  std::optional<Snapshot> input_snapshot = inputs[0]->GetSnapshot(
      "RuntimeEffectContents", renderer, entity, input_limit);
  g_blur_keeps_whole_input_grid = previous_grid;
  if (!input_snapshot.has_value()) {
    return std::nullopt;
  }
  // Where the shader's FlutterFragCoord() starts, in the coordinates it
  // would have without the opt-in. Zero unless the input is clipped below.
  Point clipped_input_origin;
  bool clipped_input_written = false;

  std::optional<Rect> maybe_input_coverage = input_snapshot->GetCoverage();
  if (!maybe_input_coverage.has_value()) {
    return std::nullopt;
  }

  // If the input snapshot does not have an identity transform the
  // ImageFilter.shader will not correctly render as it does not know what the
  // transform is in order to incorporate this into sampling. We need to
  // re-rasterize the input snapshot so that the transform is absorbed into the
  // texture.
  // We can technically render this only when the snapshot is just a translated
  // version of the original. Unfortunately there isn't a way to test for that
  // though. Blur with low sigmas will return a transform that doesn't scale but
  // has a tiny offset to account for the blur radius. That's indistinguishable
  // from `ImageFilter.compose` which slightly increase the size to account for
  // rounding errors and add an offset. Said another way; ideally we would skip
  // this branch for the unit test `ComposePaintRuntimeOuter`, but do it for
  // `ComposeBackdropRuntimeOuterBlurInner`.
  const Vector2 entity_offset =
      Vector2(entity.GetTransform().m[12], entity.GetTransform().m[13]);
  const bool direct_input =
      clipped_input && CanSampleDirectly(*uniforms_, *input_snapshot,
                                         *maybe_input_coverage, *coverage_hint);
  if (!direct_input && input_snapshot->ShouldRasterizeForRuntimeEffects()) {
    Matrix inverse = input_snapshot->transform.Invert();
    Quad quad = inverse.Transform(Quad{
        coverage.GetLeftTop(),     //
        coverage.GetRightTop(),    //
        coverage.GetLeftBottom(),  //
        coverage.GetRightBottom()  //
    });
    TextureContents texture_contents;
    texture_contents.SetTexture(input_snapshot->texture);
    std::optional<Rect> bounds =
        Rect::MakePointBounds(quad.begin(), quad.end());
    // With the opt-in, rasterize only the clip, on the same pixel grid as
    // the full input (whole pixels from |entity_offset|), so every pixel
    // under the clip gets the value it would have had.
    std::optional<Rect> clipped_rect;
    if (clipped_input) {
      std::optional<Rect> limited =
          coverage_hint->Expand(kClippedInputSampleMargin)
              .Intersection(coverage);
      if (limited.has_value() && !limited->IsEmpty()) {
        Scalar left =
            entity_offset.x + std::floor(limited->GetLeft() - entity_offset.x);
        Scalar top =
            entity_offset.y + std::floor(limited->GetTop() - entity_offset.y);
        Scalar right =
            entity_offset.x + std::ceil(limited->GetRight() - entity_offset.x);
        Scalar bottom =
            entity_offset.y + std::ceil(limited->GetBottom() - entity_offset.y);
        clipped_rect = Rect::MakeLTRB(left, top, right, bottom);
        Quad clipped_quad = inverse.Transform(Quad{
            clipped_rect->GetLeftTop(),     //
            clipped_rect->GetRightTop(),    //
            clipped_rect->GetLeftBottom(),  //
            clipped_rect->GetRightBottom()  //
        });
        bounds =
            Rect::MakePointBounds(clipped_quad.begin(), clipped_quad.end());
      }
    }
    if (bounds.has_value()) {
      texture_contents.SetSourceRect(bounds.value());
      texture_contents.SetDestinationRect(clipped_rect.value_or(coverage));
      texture_contents.SetStencilEnabled(false);
      texture_contents.SetSamplerDescriptor(input_snapshot->sampler_descriptor);

      // Use an AnonymousContents to restore the padding around the input that
      // may have been cut out with a clip rect to maintain the correct
      // coordinates for the fragment shader to perform.
      auto anonymous_contents = AnonymousContents::Make(
          [&texture_contents](const ContentContext& renderer,
                              const Entity& entity, RenderPass& pass) -> bool {
            return texture_contents.Render(renderer, entity, pass);
          },
          [maybe_input_coverage, entity_offset,
           clipped_rect](const Entity& entity) -> std::optional<Rect> {
            if (clipped_rect.has_value()) {
              return clipped_rect;
            }
            Rect coverage = maybe_input_coverage.value();
            // The LT values come from the offset of the clip rect, that creates
            // the clipping effect on the content that will be rendered from
            // the fragment shader.  The RB values define the region we'll be
            // synthesizing and ultimately defines the width and the height of
            // the rasterized image.  The LT values can be thought of shifting
            // the window that will be rasterized. Since we are shifting from
            // the top-left corner, that is effectively pushing the the bottom
            // right corner lower, outside of the rendering space.  So, we can
            // clamp those values to the coverage's RB values.  This doesn't
            // cause the fragment shader's rendering to deform because the
            // magic width/height values sent to the fragment shader don't take
            // the rasterized image's size into account.
            return Rect::MakeLTRB(entity_offset.x, entity_offset.y,
                                  coverage.GetRight(), coverage.GetBottom());
          });

      Entity entity;
      // In order to maintain precise coordinates in the fragment shader we need
      // to eliminate the padding typically given to RenderToSnapshot results.
      input_snapshot = anonymous_contents->RenderToSnapshot(
          renderer, entity, {.coverage_expansion = 0});
      if (!input_snapshot.has_value()) {
        return std::nullopt;
      }
      if (clipped_rect.has_value()) {
        clipped_input_origin = clipped_rect->GetOrigin() - entity_offset;
        clipped_input_written = true;
      }
    }
  }

  // The shader is required to have at least one sampler, the first of
  // which is treated as the input and a vec2 size uniform to compute the
  // offsets. These are validated at the dart:ui layer, but to avoid crashes we
  // check here too.
  if (texture_inputs_.size() < 1 || uniforms_->size() < 8) {
    VALIDATION_LOG
        << "Invalid fragment shader in RuntimeEffectFilterContents. "
        << "Shader must have at least one sampler and a vec2 size uniform.";
    return std::nullopt;
  }

  // Update uniform values.
  std::vector<RuntimeEffectContents::TextureInput> texture_input_copy =
      texture_inputs_;
  texture_input_copy[0].texture = input_snapshot->texture;

  Size size = Size(input_snapshot->texture->GetSize());
  memcpy(uniforms_->data(), &size, sizeof(Size));
  std::shared_ptr<std::vector<uint8_t>> uniforms = uniforms_;
  if (clipped_input) {
    // A copy: the opt-in marker in the shared uniforms must survive for the
    // next frame. An input that was not rasterized again starts at zero.
    uniforms = std::make_shared<std::vector<uint8_t>>(*uniforms_);
    if (direct_input) {
      // Render the effect at the destination resolution. Its local fragment
      // coordinates are now in texels of the input, including for dot lookups.
      texture_input_copy[0].sampler_descriptor =
          input_snapshot->sampler_descriptor;
      float scale[2] = {input_snapshot->transform.m[0],
                        input_snapshot->transform.m[5]};
      memcpy(uniforms->data() + 4 * sizeof(float), scale, sizeof(scale));
    }
    if (!clipped_input_written) {
      // Not rasterized again: the shader runs over the input snapshot as it
      // is, whose texture may start inside the clip.
      clipped_input_origin = Point(input_snapshot->transform.m[12],
                                   input_snapshot->transform.m[13]) -
                             entity_offset;
    }
    float origin[2] = {clipped_input_origin.x, clipped_input_origin.y};
    memcpy(uniforms->data() + 2 * sizeof(float), origin, sizeof(origin));
  }

  Matrix snapshot_transform = input_snapshot->transform;
  //----------------------------------------------------------------------------
  /// Create AnonymousContents for rendering.
  ///
  RenderProc render_proc = [snapshot_transform, input_snapshot,
                            runtime_stage = runtime_stage_, uniforms = uniforms,
                            texture_inputs = texture_input_copy](
                               const ContentContext& renderer,
                               const Entity& entity, RenderPass& pass) -> bool {
    FillRectGeometry geom(Rect::MakeSize(input_snapshot->texture->GetSize()));
    RuntimeEffectContents contents(&geom);
    contents.SetRuntimeStage(runtime_stage);
    contents.SetUniformData(uniforms);
    contents.SetTextureInputs(texture_inputs);
    Entity offset_entity = entity.Clone();
    offset_entity.SetTransform(entity.GetTransform() * snapshot_transform);
    return contents.Render(renderer, offset_entity, pass);
  };

  CoverageProc coverage_proc =
      [coverage](const Entity& entity) -> std::optional<Rect> {
    return coverage;
  };

  auto contents = AnonymousContents::Make(render_proc, coverage_proc);

  Entity sub_entity;
  sub_entity.SetContents(std::move(contents));
  sub_entity.SetBlendMode(entity.GetBlendMode());
  sub_entity.SetTransform(input_snapshot->transform *
                          snapshot_transform.Invert());

  return sub_entity;
}

// |FilterContents|
std::optional<Rect> RuntimeEffectFilterContents::GetFilterSourceCoverage(
    const Matrix& effect_transform,
    const Rect& output_limit) const {
  return output_limit;
}

}  // namespace impeller
