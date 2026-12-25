// SPDX-License-Identifier: MIT

#include <algorithm>
#include <memory>
#include <string>

#include <gman/export.h>
#include <gman/gmanbsdf.h>
#include <gman/gmanloadable.h>
#include <gman/gmanshaderparams.h>
#include <gman/gmansurfaceshader.h>
#include <gman/gmantexture.h>

#include "gildednormal.h"

/*
 * surface gilded(float Ka=1, Ks=1, roughness=.1, bump=0, normalgreendown=0; string texturename="", normalname="")
 *
 * Gold leaf: shinymetal's Cs-tinted specular metal with a surface texture.
 *
 *   texturename  an image read as colour at (s, t); it tints the metal, scales its roughness and, through its
 *                luminance, bumps its normal. Empty, the texture is white and the shader is shinymetal without its
 *                environment term.
 *   roughness    the lobe's roughness at a white texel; it is multiplied by clamp(3 - 2L, 0.3, 2), L the texel's
 *                Rec. 709 luminance, so darker texels are rougher.
 *   bump         how far the luminance gradient bends the shading normal along the surface tangents dPdu and dPdv;
 *                0 leaves the normal alone. Declare it, or pass it inline as "float bump" [6].
 *   normalname   a tangent-space normal map read at (s, t): each channel c in [0, 1] decodes to 2c - 1 along the
 * tangent dPdu, the bitangent and N, as in paintedplastic. It gives the foil edges the colour texture cannot, and wins
 * over bump. Declare it, or pass it inline as "string normalname" ["build/foilnormal.tif"]. normalgreendown  nonzero
 * reads a DirectX map, green along +dPdv; zero, the default, an OpenGL map, along -dPdv. Ka, Ks       ambient and
 * specular weights, as in shinymetal.
 *
 * The path tracer samples, and the ray tracer lights, one GGX lobe of Ks * Cs * texture; the z-buffer shades the same
 * colour, roughness and bent normal with specular(). The normal stays unbent where a tangent is zero, as at a sphere's
 * poles.
 */
namespace gmanshader {

namespace {

constexpr RtFloat kBumpStep = 1.0f / 2048.0f;
constexpr double kRoughnessScaleMin = 0.3;
constexpr double kRoughnessScaleMax = 2.0;

double luminance(GMANColor const& c) { return 0.2126 * c.getRed() + 0.7152 * c.getGreen() + 0.0722 * c.getBlue(); }

std::shared_ptr<gman::Texture const> resolveNamed(gman::TextureResolver const& textures, std::string const& name) {
  if (name.empty()) {
    return nullptr;
  }
  return textures.resolve(name);
}

} // namespace

class gilded : public GMANSurfaceShader {
public:
  gilded(GMANParameterList const& parameters, gman::TextureResolver const& textures)
      : ka(getFloatParam(parameters, RI_KA, 1.0f)), ks(getFloatParam(parameters, RI_KS, 1.0f)),
        roughness(getFloatParam(parameters, RI_ROUGHNESS, 0.1f)),
        baseMap(resolveNamed(textures, getStringParam(parameters, RI_TEXTURENAME, std::string()))),
        bump(getFloatParam(parameters, "bump", 0.0f)),
        normalMap(resolveNamed(textures, getStringParam(parameters, "normalname", std::string()))),
        normalgreendown(getFloatParam(parameters, "normalgreendown", 0.0f) != 0.0f) {}

  GMANColor computeCi(GMANSurfaceEnv const& se) const override;
  GMANColor computeOi(GMANSurfaceEnv const& se) const override;
  gman::BSDF bsdf(GMANSurfaceEnv const& se) const override;
  bool definesBSDF() const override { return true; }

private:
  GMANColor tint(GMANSurfaceEnv const& se) const;
  RtFloat texturedRoughness(GMANColor const& tinted) const;
  GMANVector shadingNormal(GMANSurfaceEnv const& se) const;
  GMANVector mappedShadingNormal(GMANSurfaceEnv const& se) const;
  double luminanceAt(GMANSurfaceEnv const& se, RtFloat s, RtFloat t) const;

  RtFloat const ka;
  RtFloat const ks;
  RtFloat const roughness;
  std::shared_ptr<gman::Texture const> const baseMap;
  RtFloat const bump;
  std::shared_ptr<gman::Texture const> const normalMap;
  bool const normalgreendown;
};

GMANColor gilded::tint(GMANSurfaceEnv const& se) const {
  return baseMap ? se.texture(*baseMap, se.s, se.t) : GMANColor(1.0f, 1.0f, 1.0f);
}

RtFloat gilded::texturedRoughness(GMANColor const& tinted) const {
  double const scale = std::clamp(3.0 - 2.0 * luminance(tinted), kRoughnessScaleMin, kRoughnessScaleMax);
  return static_cast<RtFloat>(roughness * scale);
}

double gilded::luminanceAt(GMANSurfaceEnv const& se, RtFloat s, RtFloat t) const {
  return luminance(se.texture(*baseMap, s, t));
}

GMANVector gilded::mappedShadingNormal(GMANSurfaceEnv const& se) const {
  GMANColor const texel = se.texture(*normalMap, se.s, se.t);
  GMANVector const bent =
      mappedNormal(se.N, se.dPdu, se.dPdv, texel.getRed(), texel.getGreen(), texel.getBlue(), normalgreendown);
  return gman::ensureValidReflection(se.Ng, -se.I, bent);
}

GMANVector gilded::shadingNormal(GMANSurfaceEnv const& se) const {
  if (normalMap) {
    return mappedShadingNormal(se);
  }
  if (!baseMap || bump == 0.0f) {
    return se.N;
  }
  auto const dLs =
      static_cast<RtFloat>(luminanceAt(se, se.s + kBumpStep, se.t) - luminanceAt(se, se.s - kBumpStep, se.t));
  auto const dLt =
      static_cast<RtFloat>(luminanceAt(se, se.s, se.t + kBumpStep) - luminanceAt(se, se.s, se.t - kBumpStep));
  return bentNormal(se.N, se.dPdu, se.dPdv, dLs, dLt, bump);
}

GMANColor gilded::computeCi(GMANSurfaceEnv const& se) const {
  GMANColor const tinted = tint(se);
  GMANVector nf = se.faceforward(shadingNormal(se), se.I, se.Ng);
  GMANVector const toViewer(-se.I.getX(), -se.I.getY(), -se.I.getZ());
  GMANVector const vf = gman::normalized(toViewer).value_or(toViewer);

  GMANColor const lit = se.ambient() * ka + se.specular(nf, vf, texturedRoughness(tinted)) * ks;

  return GMANColor(se.Os.getRed() * se.Cs.getRed() * tinted.getRed() * lit.getRed(),
                   se.Os.getGreen() * se.Cs.getGreen() * tinted.getGreen() * lit.getGreen(),
                   se.Os.getBlue() * se.Cs.getBlue() * tinted.getBlue() * lit.getBlue());
}

GMANColor gilded::computeOi(GMANSurfaceEnv const& se) const { return se.Os; }

gman::BSDF gilded::bsdf(GMANSurfaceEnv const& se) const {
  GMANColor const tinted = tint(se);
  auto builder = gman::BSDFBuilder(shadingNormal(se));
  GMANColor const weight =
      clampAlbedo(GMANColor(ks * se.Cs.getRed() * tinted.getRed(), ks * se.Cs.getGreen() * tinted.getGreen(),
                            ks * se.Cs.getBlue() * tinted.getBlue()));
  builder.addGGX(weight, alphaFromRoughness(texturedRoughness(tinted)));
  return builder.build();
}

} // namespace gmanshader

static GMANLoadableObjectInfo loadableInfo = {
    "Gilded surface shader",
    "still-life-material",
    "A GMAN SurfaceShader for gold leaf: Cs-tinted specular metal with a surface texture that tints it, roughens it "
    "and bumps its normal.",
};

extern "C" GMAN_PLUGIN_EXPORT GMANLoadableObjectInfo* GMANGetLoadableInfo(void) { return &loadableInfo; }

extern "C" GMAN_PLUGIN_EXPORT GMANShader* GMANLoadShader(GMANParameterList const& parameters,
                                                         gman::TextureResolver const& textures) {
  return new gmanshader::gilded(parameters, textures);
}

extern "C" GMAN_PLUGIN_EXPORT void GMANDestroyShader(GMANShader* shader) { delete shader; }
