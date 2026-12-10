import unreal

asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
mel = unreal.MaterialEditingLibrary

default_white = unreal.EditorAssetLibrary.load_asset("/Engine/EngineResources/WhiteSquareTexture")
default_black = unreal.EditorAssetLibrary.load_asset("/Engine/EngineResources/Black")

# Create/load a guaranteed linear (sRGB=False) default texture for Linear Color samplers
# (NormalTex, SpecularTex, WeightMapTex, WaterNormalTex, WaterMaskTex) so UE5 SM5/SM6 compiles cleanly.
linear_tex_path = "/Game/Materials/T_AlbionLinearWhite"
if not unreal.EditorAssetLibrary.does_asset_exist(linear_tex_path):
    unreal.EditorAssetLibrary.duplicate_asset("/Engine/EngineResources/WhiteSquareTexture", linear_tex_path)
default_linear = unreal.EditorAssetLibrary.load_asset(linear_tex_path)
if default_linear:
    default_linear.set_editor_property("srgb", False)
    default_linear.set_editor_property("compression_settings", unreal.TextureCompressionSettings.TC_DEFAULT)
    unreal.EditorAssetLibrary.save_loaded_asset(default_linear, False)


def set_linear_tex_param(node, param_name):
    node.set_editor_property("parameter_name", param_name)
    if default_linear:
        node.set_editor_property("texture", default_linear)
    node.set_editor_property("sampler_type", unreal.MaterialSamplerType.SAMPLERTYPE_LINEAR_COLOR)


def get_or_create_material(name):
    mat_path = f"/Game/Materials/{name}"
    if not unreal.EditorAssetLibrary.does_asset_exist(mat_path):
        factory = unreal.MaterialFactoryNew()
        mat = asset_tools.create_asset(name, "/Game/Materials", unreal.Material, factory)
    else:
        mat = unreal.EditorAssetLibrary.load_asset(mat_path)
    mel.delete_all_material_expressions(mat)
    return mat, mat_path


def make_normal_from_rg(mat, tex_node, x, y):
    """Reconstructs tangent-space normal from RG channels (works identically for BC5, BC3, BC1, BGRA8)."""
    mask_rg = mel.create_material_expression(mat, unreal.MaterialExpressionComponentMask, x, y)
    mask_rg.set_editor_property("r", True)
    mask_rg.set_editor_property("g", True)
    mask_rg.set_editor_property("b", False)
    mask_rg.set_editor_property("a", False)
    mel.connect_material_expressions(tex_node, "RGB", mask_rg, "")

    c2 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, x, y + 80)
    c2.set_editor_property("r", 2.0)
    mul2 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, x + 150, y)
    mel.connect_material_expressions(mask_rg, "", mul2, "A")
    mel.connect_material_expressions(c2, "", mul2, "B")

    cm1 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, x + 150, y + 80)
    cm1.set_editor_property("r", -1.0)
    add_m1 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, x + 290, y)
    mel.connect_material_expressions(mul2, "", add_m1, "A")
    mel.connect_material_expressions(cm1, "", add_m1, "B")

    derive_z = mel.create_material_expression(mat, unreal.MaterialExpressionDeriveNormalZ, x + 430, y)
    mel.connect_material_expressions(add_m1, "", derive_z, "InXY")
    return derive_z


def build_albion_surface_material(name, masked=False, fade=False):
    mat, mat_path = get_or_create_material(name)

    if fade:
        # Fade variant: the guest's dithered entity fade (camera-occlusion fade, death fades). Opacity comes per
        # primitive from custom primitive data [0] ("FadeOpacity", default 1) through DitherTemporalAA.
        mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_MASKED)
        mat.set_editor_property("two_sided", masked)
        mat.set_editor_property("opacity_mask_clip_value", 0.50 if not masked else 0.40)
    elif masked:
        mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_MASKED)
        mat.set_editor_property("two_sided", True)
        mat.set_editor_property("opacity_mask_clip_value", 0.40)
    else:
        mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_OPAQUE)
        mat.set_editor_property("two_sided", False)

    # Non-skinned stock entity models render as instances of runtime static meshes (ISM): without this
    # usage flag the engine silently falls back to the grid default material for those instances.
    mat.set_editor_property("used_with_instanced_static_meshes", True)

    # 1. BaseColor: BaseColorTex * VertexColor * TintColor
    tex_param = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -860, -260)
    tex_param.set_editor_property("parameter_name", "BaseColorTex")
    if default_white:
        tex_param.set_editor_property("texture", default_white)

    vc = mel.create_material_expression(mat, unreal.MaterialExpressionVertexColor, -860, -40)

    tint = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, -860, 120)
    tint.set_editor_property("parameter_name", "TintColor")
    tint.set_editor_property("default_value", unreal.LinearColor(1.0, 1.0, 1.0, 1.0))

    mul1 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -560, -180)
    mel.connect_material_expressions(tex_param, "RGB", mul1, "A")
    mel.connect_material_expressions(vc, "RGB", mul1, "B")

    mul2 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -360, -140)
    mel.connect_material_expressions(mul1, "", mul2, "A")
    mel.connect_material_expressions(tint, "RGB", mul2, "B")
    mel.connect_material_property(mul2, "", unreal.MaterialProperty.MP_BASE_COLOR)

    # 2. Specular / Roughness driven by optional SpecularTex (RGB=intensity, A=gloss)
    spec_tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -1020, 320)
    set_linear_tex_param(spec_tex, "SpecularTex")

    has_spec = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -1020, 540)
    has_spec.set_editor_property("parameter_name", "HasSpecularTex")
    has_spec.set_editor_property("default_value", 0.0)

    rough_default = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -760, 260)
    rough_default.set_editor_property("parameter_name", "Roughness")
    rough_default.set_editor_property("default_value", 0.84 if masked else 0.78)

    # Gloss from SpecularTex.A -> Roughness = Clamp(1.0 - A * 0.72, 0.20, 0.94)
    gloss_scale = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -800, 420)
    gloss_scale.set_editor_property("r", 0.72)
    mul_gloss = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -660, 400)
    mel.connect_material_expressions(spec_tex, "A", mul_gloss, "A")
    mel.connect_material_expressions(gloss_scale, "", mul_gloss, "B")

    inv_gloss = mel.create_material_expression(mat, unreal.MaterialExpressionOneMinus, -520, 400)
    mel.connect_material_expressions(mul_gloss, "", inv_gloss, "")

    clamp_rough = mel.create_material_expression(mat, unreal.MaterialExpressionClamp, -380, 400)
    clamp_rough.set_editor_property("min_default", 0.20)
    clamp_rough.set_editor_property("max_default", 0.94)
    mel.connect_material_expressions(inv_gloss, "", clamp_rough, "")

    lerp_rough = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -200, 320)
    mel.connect_material_expressions(rough_default, "", lerp_rough, "A")
    mel.connect_material_expressions(clamp_rough, "", lerp_rough, "B")
    mel.connect_material_expressions(has_spec, "", lerp_rough, "Alpha")
    mel.connect_material_property(lerp_rough, "", unreal.MaterialProperty.MP_ROUGHNESS)

    spec_default = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -760, 560)
    spec_default.set_editor_property("parameter_name", "Specular")
    spec_default.set_editor_property("default_value", 0.15 if masked else 0.26)

    luma_vec = mel.create_material_expression(mat, unreal.MaterialExpressionConstant3Vector, -800, 660)
    luma_vec.set_editor_property("constant", unreal.LinearColor(0.30, 0.59, 0.11, 0.0))
    spec_luma = mel.create_material_expression(mat, unreal.MaterialExpressionDotProduct, -620, 620)
    mel.connect_material_expressions(spec_tex, "RGB", spec_luma, "A")
    mel.connect_material_expressions(luma_vec, "", spec_luma, "B")

    clamp_spec = mel.create_material_expression(mat, unreal.MaterialExpressionClamp, -460, 620)
    clamp_spec.set_editor_property("min_default", 0.04)
    clamp_spec.set_editor_property("max_default", 0.85)
    mel.connect_material_expressions(spec_luma, "", clamp_spec, "")

    lerp_spec = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -240, 560)
    mel.connect_material_expressions(spec_default, "", lerp_spec, "A")
    mel.connect_material_expressions(clamp_spec, "", lerp_spec, "B")
    mel.connect_material_expressions(has_spec, "", lerp_spec, "Alpha")
    mel.connect_material_property(lerp_spec, "", unreal.MaterialProperty.MP_SPECULAR)

    # 3. Normal Map: optional NormalTex (linear RG -> DeriveNormalZ) blended with flat (0,0,1)
    norm_tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -1240, 820)
    set_linear_tex_param(norm_tex, "NormalTex")

    derived_n = make_normal_from_rg(mat, norm_tex, -960, 820)

    flat_n = mel.create_material_expression(mat, unreal.MaterialExpressionConstant3Vector, -640, 960)
    flat_n.set_editor_property("constant", unreal.LinearColor(0.0, 0.0, 1.0, 0.0))

    has_norm = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -640, 1080)
    has_norm.set_editor_property("parameter_name", "HasNormalTex")
    has_norm.set_editor_property("default_value", 0.0)

    lerp_n = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -320, 860)
    mel.connect_material_expressions(flat_n, "", lerp_n, "A")
    mel.connect_material_expressions(derived_n, "", lerp_n, "B")
    mel.connect_material_expressions(has_norm, "", lerp_n, "Alpha")
    mel.connect_material_property(lerp_n, "", unreal.MaterialProperty.MP_NORMAL)

    # 4. Self-Illumination / Emissive channel
    emissive_tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -860, 1220)
    emissive_tex.set_editor_property("parameter_name", "EmissiveTex")
    if default_black:
        emissive_tex.set_editor_property("texture", default_black)

    emissive_scale = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -620, 1340)
    emissive_scale.set_editor_property("parameter_name", "EmissiveScale")
    emissive_scale.set_editor_property("default_value", 0.0)

    mul_em = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -380, 1240)
    mel.connect_material_expressions(emissive_tex, "RGB", mul_em, "A")
    mel.connect_material_expressions(emissive_scale, "", mul_em, "B")
    mel.connect_material_property(mul_em, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    if fade:
        fade_param = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -860, 1500)
        fade_param.set_editor_property("parameter_name", "FadeOpacity")
        fade_param.set_editor_property("default_value", 1.0)
        fade_param.set_editor_property("use_custom_primitive_data", True)
        fade_param.set_editor_property("primitive_data_index", 0)
        dither_fn = unreal.load_asset("/Engine/Functions/Engine_MaterialFunctions02/Utility/DitherTemporalAA.DitherTemporalAA")
        dither = mel.create_material_expression(mat, unreal.MaterialExpressionMaterialFunctionCall, -560, 1500)
        dither.set_editor_property("material_function", dither_fn)
        mel.connect_material_expressions(fade_param, "", dither, "Alpha Threshold")
        if masked:
            # Texture cut-out (clip 0.4) and the fade combined: alpha * dithered fade.
            mul_mask = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -320, 1500)
            mel.connect_material_expressions(tex_param, "A", mul_mask, "A")
            mel.connect_material_expressions(dither, "", mul_mask, "B")
            mel.connect_material_property(mul_mask, "", unreal.MaterialProperty.MP_OPACITY_MASK)
        else:
            mel.connect_material_property(dither, "", unreal.MaterialProperty.MP_OPACITY_MASK)
    elif masked:
        mel.connect_material_property(tex_param, "A", unreal.MaterialProperty.MP_OPACITY_MASK)

    mel.recompile_material(mat)
    unreal.EditorAssetLibrary.save_loaded_asset(mat, False)
    unreal.log(f"Created and saved {mat_path} (masked={masked})")


def build_albion_terrain_material():
    """4-layer EHF splatted opaque terrain material with world-space tiling and per-layer normal maps."""
    mat, mat_path = get_or_create_material("M_AlbionTerrain")
    mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_OPAQUE)
    mat.set_editor_property("two_sided", False)

    # Chunk-local UV0 -> WeightMapTex (RGBA8 normalized weights for 4 dominant chunk layers)
    weight_tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -1500, -400)
    set_linear_tex_param(weight_tex, "WeightMapTex")

    # World position in guest meters, shared by both ground and cliff projections.
    world_pos = mel.create_material_expression(mat, unreal.MaterialExpressionWorldPosition, -1820, 80)
    inv100 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -1820, 170)
    inv100.set_editor_property("r", 0.01)
    world_m = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -1620, 80)
    mel.connect_material_expressions(world_pos, "", world_m, "A")
    mel.connect_material_expressions(inv100, "", world_m, "B")

    mask_xy = mel.create_material_expression(mat, unreal.MaterialExpressionComponentMask, -1460, 80)
    mask_xy.set_editor_property("r", True)
    mask_xy.set_editor_property("g", True)
    mask_xy.set_editor_property("b", False)
    mask_xy.set_editor_property("a", False)
    mel.connect_material_expressions(world_m, "", mask_xy, "")

    # Per-layer tile scales (cycles per meter: e.g. 0.125 = 8m tile)
    tile_scales = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, -1620, 320)
    tile_scales.set_editor_property("parameter_name", "LayerTileScales")
    tile_scales.set_editor_property("default_value", unreal.LinearColor(0.125, 0.125, 0.125, 0.125))

    # Only the baked cliff channel needs side projections. Ordinary terrain keeps
    # its existing texture fetches and the detail mask defaults to zero.
    cliff_mask = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, -1600, -680)
    cliff_mask.set_editor_property("parameter_name", "CliffLayerMask")
    cliff_mask.set_editor_property("default_value", unreal.LinearColor(0, 0, 0, 0))

    cliff_weight = mel.create_material_expression(mat, unreal.MaterialExpressionDotProduct, -1400, -610)
    mel.connect_material_expressions(weight_tex, "RGBA", cliff_weight, "A")
    mel.connect_material_expressions(cliff_mask, "RGBA", cliff_weight, "B")

    cliff_tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureObjectParameter, -1630, -900)
    cliff_tex.set_editor_property("parameter_name", "CliffTex")
    cliff_tex.set_editor_property("texture", default_white)
    cliff_scale = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -1630, -780)
    cliff_scale.set_editor_property("parameter_name", "CliffTileScale")
    cliff_scale.set_editor_property("default_value", 0.125)

    cliff_color = mel.create_material_expression(mat, unreal.MaterialExpressionCustom, -1160, -750)
    cliff_color.set_editor_property("description", "Project cliff rock onto the terrain faces")
    cliff_color.set_editor_property("output_type", unreal.CustomMaterialOutputType.CMOT_FLOAT3)
    sources = {"PosMeters": world_m, "TileScale": cliff_scale, "Rock": cliff_tex, "Weight": cliff_weight}
    inputs = []
    for name in sources:
        custom_input = unreal.CustomInput()
        custom_input.set_editor_property("input_name", name)
        inputs.append(custom_input)
    cliff_color.set_editor_property("inputs", inputs)
    for name, source in sources.items():
        mel.connect_material_expressions(source, "", cliff_color, name)
    cliff_color.set_editor_property("code", """
        float3 P = PosMeters * TileScale;
        float3 Dx = ddx(P);
        float3 Dy = ddy(P);
        [branch] if (Weight <= 0.0) return float3(0.0, 0.0, 0.0);

        float3 Axis = abs(cross(Dx, Dy));
        Axis /= max(max(Axis.x, max(Axis.y, Axis.z)), 1e-8);
        float3 Blend = Axis * Axis;
        Blend *= Blend;
        Blend /= max(Blend.x + Blend.y + Blend.z, 1e-5);

        float3 X = Texture2DSampleGrad(Rock, RockSampler, P.yz, Dx.yz, Dy.yz).rgb;
        float3 Y = Texture2DSampleGrad(Rock, RockSampler, P.xz, Dx.xz, Dy.xz).rgb;
        float3 Z = Texture2DSampleGrad(Rock, RockSampler, P.xy, Dx.xy, Dy.xy).rgb;
        return Weight * (X * Blend.x + Y * Blend.y + Z * Blend.z);
    """)

    channels = ["R", "G", "B", "A"]
    color_terms = []
    normal_terms = []

    for i in range(4):
        row_y = -240 + i * 320
        ch = channels[i]

        uv_mul = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -1240, row_y)
        mel.connect_material_expressions(mask_xy, "", uv_mul, "A")
        mel.connect_material_expressions(tile_scales, ch, uv_mul, "B")

        diff = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -1020, row_y - 40)
        diff.set_editor_property("parameter_name", f"Layer{i}Tex")
        if default_white:
            diff.set_editor_property("texture", default_white)
        mel.connect_material_expressions(uv_mul, "", diff, "Coordinates")

        weighted_col = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -760, row_y - 40)
        mel.connect_material_expressions(diff, "RGB", weighted_col, "A")
        regular_mask = mel.create_material_expression(mat, unreal.MaterialExpressionOneMinus, -1010, row_y - 130)
        mel.connect_material_expressions(cliff_mask, ch, regular_mask, "")
        regular_weight = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -890, row_y - 130)
        mel.connect_material_expressions(weight_tex, ch, regular_weight, "A")
        mel.connect_material_expressions(regular_mask, "", regular_weight, "B")
        mel.connect_material_expressions(regular_weight, "", weighted_col, "B")
        color_terms.append(weighted_col)

        norm = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -1020, row_y + 110)
        set_linear_tex_param(norm, f"Layer{i}Normal")
        mel.connect_material_expressions(uv_mul, "", norm, "Coordinates")

        weighted_n = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -760, row_y + 110)
        mel.connect_material_expressions(norm, "RGB", weighted_n, "A")
        mel.connect_material_expressions(weight_tex, ch, weighted_n, "B")
        normal_terms.append(weighted_n)

    # Sum weighted colors
    add_c01 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -540, -160)
    mel.connect_material_expressions(color_terms[0], "", add_c01, "A")
    mel.connect_material_expressions(color_terms[1], "", add_c01, "B")

    add_c23 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -540, 80)
    mel.connect_material_expressions(color_terms[2], "", add_c23, "A")
    mel.connect_material_expressions(color_terms[3], "", add_c23, "B")

    add_c = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -360, -40)
    mel.connect_material_expressions(add_c01, "", add_c, "A")
    mel.connect_material_expressions(add_c23, "", add_c, "B")

    with_cliffs = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -260, -20)
    mel.connect_material_expressions(add_c, "", with_cliffs, "A")
    mel.connect_material_expressions(cliff_color, "", with_cliffs, "B")

    vc = mel.create_material_expression(mat, unreal.MaterialExpressionVertexColor, -360, -220)
    mul_vc = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -180, -80)
    mel.connect_material_expressions(with_cliffs, "", mul_vc, "A")
    mel.connect_material_expressions(vc, "RGB", mul_vc, "B")

    # Optional baked terrain lightmap (.lmp) modulated gently with sky tether so outdoor ground stays rich
    lm_uv0 = mel.create_material_expression(mat, unreal.MaterialExpressionTextureCoordinate, -980, -760)
    lm_rect = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, -980, -640)
    lm_rect.set_editor_property("parameter_name", "LightmapRect")
    lm_rect.set_editor_property("default_value", unreal.LinearColor(0.0, 0.0, 1.0, 1.0))

    lm_size = mel.create_material_expression(mat, unreal.MaterialExpressionComponentMask, -760, -640)
    lm_size.set_editor_property("r", False)
    lm_size.set_editor_property("g", False)
    lm_size.set_editor_property("b", True)
    lm_size.set_editor_property("a", True)
    mel.connect_material_expressions(lm_rect, "", lm_size, "")

    lm_off = mel.create_material_expression(mat, unreal.MaterialExpressionComponentMask, -760, -540)
    lm_off.set_editor_property("r", True)
    lm_off.set_editor_property("g", True)
    lm_off.set_editor_property("b", False)
    lm_off.set_editor_property("a", False)
    mel.connect_material_expressions(lm_rect, "", lm_off, "")

    lm_scaled = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -580, -720)
    mel.connect_material_expressions(lm_uv0, "", lm_scaled, "A")
    mel.connect_material_expressions(lm_size, "", lm_scaled, "B")

    lm_uv = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -420, -680)
    mel.connect_material_expressions(lm_scaled, "", lm_uv, "A")
    mel.connect_material_expressions(lm_off, "", lm_uv, "B")

    lm_tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -260, -700)
    lm_tex.set_editor_property("parameter_name", "LightmapTex")
    if default_white:
        lm_tex.set_editor_property("texture", default_white)
    mel.connect_material_expressions(lm_uv, "", lm_tex, "Coordinates")

    # Sky-tethered bake lift: clamp(lm * 1.45 + 0.36, 0.44, 1.35)
    lm_gain = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -80, -780)
    lm_gain.set_editor_property("r", 1.45)
    lm_mul = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, 40, -720)
    mel.connect_material_expressions(lm_tex, "RGB", lm_mul, "A")
    mel.connect_material_expressions(lm_gain, "", lm_mul, "B")

    lm_floor = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, 40, -620)
    lm_floor.set_editor_property("r", 0.36)
    lm_add = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, 180, -700)
    mel.connect_material_expressions(lm_mul, "", lm_add, "A")
    mel.connect_material_expressions(lm_floor, "", lm_add, "B")

    lm_clamp = mel.create_material_expression(mat, unreal.MaterialExpressionClamp, 320, -700)
    lm_clamp.set_editor_property("min_default", 0.44)
    lm_clamp.set_editor_property("max_default", 1.35)
    mel.connect_material_expressions(lm_add, "", lm_clamp, "")

    lm_one = mel.create_material_expression(mat, unreal.MaterialExpressionConstant3Vector, 320, -540)
    lm_one.set_editor_property("constant", unreal.LinearColor(1.0, 1.0, 1.0, 1.0))

    lm_str = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, 320, -400)
    lm_str.set_editor_property("parameter_name", "LightmapStrength")
    lm_str.set_editor_property("default_value", 0.0)

    lm_lerp = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, 500, -560)
    mel.connect_material_expressions(lm_one, "", lm_lerp, "A")
    mel.connect_material_expressions(lm_clamp, "", lm_lerp, "B")
    mel.connect_material_expressions(lm_str, "", lm_lerp, "Alpha")

    final_base = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, 660, -240)
    mel.connect_material_expressions(mul_vc, "", final_base, "A")
    mel.connect_material_expressions(lm_lerp, "", final_base, "B")
    mel.connect_material_property(final_base, "", unreal.MaterialProperty.MP_BASE_COLOR)

    # Sum weighted normal RG -> DeriveNormalZ -> lerp with flat (0,0,1)
    add_n01 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -540, 360)
    mel.connect_material_expressions(normal_terms[0], "", add_n01, "A")
    mel.connect_material_expressions(normal_terms[1], "", add_n01, "B")

    add_n23 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -540, 560)
    mel.connect_material_expressions(normal_terms[2], "", add_n23, "A")
    mel.connect_material_expressions(normal_terms[3], "", add_n23, "B")

    add_n = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -380, 460)
    mel.connect_material_expressions(add_n01, "", add_n, "A")
    mel.connect_material_expressions(add_n23, "", add_n, "B")

    # Reconstruct normal Z from blended RG
    mask_nrg = mel.create_material_expression(mat, unreal.MaterialExpressionComponentMask, -240, 460)
    mask_nrg.set_editor_property("r", True)
    mask_nrg.set_editor_property("g", True)
    mask_nrg.set_editor_property("b", False)
    mask_nrg.set_editor_property("a", False)
    mel.connect_material_expressions(add_n, "", mask_nrg, "")

    c2 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -240, 550)
    c2.set_editor_property("r", 2.0)
    n_mul2 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -100, 460)
    mel.connect_material_expressions(mask_nrg, "", n_mul2, "A")
    mel.connect_material_expressions(c2, "", n_mul2, "B")

    cm1 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -100, 550)
    cm1.set_editor_property("r", -1.0)
    n_addm1 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, 40, 460)
    mel.connect_material_expressions(n_mul2, "", n_addm1, "A")
    mel.connect_material_expressions(cm1, "", n_addm1, "B")

    n_derive = mel.create_material_expression(mat, unreal.MaterialExpressionDeriveNormalZ, 180, 460)
    mel.connect_material_expressions(n_addm1, "", n_derive, "InXY")

    flat_n = mel.create_material_expression(mat, unreal.MaterialExpressionConstant3Vector, 180, 620)
    flat_n.set_editor_property("constant", unreal.LinearColor(0.0, 0.0, 1.0, 0.0))

    has_norms = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, 180, 740)
    has_norms.set_editor_property("parameter_name", "HasLayerNormals")
    has_norms.set_editor_property("default_value", 0.0)

    lerp_n = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, 360, 520)
    mel.connect_material_expressions(flat_n, "", lerp_n, "A")
    mel.connect_material_expressions(n_derive, "", lerp_n, "B")
    mel.connect_material_expressions(has_norms, "", lerp_n, "Alpha")
    mel.connect_material_property(lerp_n, "", unreal.MaterialProperty.MP_NORMAL)

    rough = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -180, 100)
    rough.set_editor_property("parameter_name", "Roughness")
    rough.set_editor_property("default_value", 0.86)
    mel.connect_material_property(rough, "", unreal.MaterialProperty.MP_ROUGHNESS)

    spec = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -180, 200)
    spec.set_editor_property("parameter_name", "Specular")
    spec.set_editor_property("default_value", 0.18)
    mel.connect_material_property(spec, "", unreal.MaterialProperty.MP_SPECULAR)

    mel.recompile_material(mat)
    unreal.EditorAssetLibrary.save_loaded_asset(mat, False)
    unreal.log(f"Created and saved {mat_path}")


def build_albion_water_material():
    """Animated translucent lake/river water material with layered scrolling ripples and a shoreline alpha mask."""
    mat, mat_path = get_or_create_material("M_AlbionWater")
    mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_TRANSLUCENT)
    mat.set_editor_property("two_sided", False)
    mat.set_editor_property("translucency_lighting_mode", unreal.TranslucencyLightingMode.TLM_SURFACE)

    # WorldPos.XY / 100.0 -> meters
    world_pos = mel.create_material_expression(mat, unreal.MaterialExpressionWorldPosition, -1480, 240)
    mask_xy = mel.create_material_expression(mat, unreal.MaterialExpressionComponentMask, -1280, 240)
    mask_xy.set_editor_property("r", True)
    mask_xy.set_editor_property("g", True)
    mask_xy.set_editor_property("b", False)
    mask_xy.set_editor_property("a", False)
    mel.connect_material_expressions(world_pos, "", mask_xy, "")

    inv100 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -1280, 330)
    inv100.set_editor_property("r", 0.01)
    world_m = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -1120, 240)
    mel.connect_material_expressions(mask_xy, "", world_m, "A")
    mel.connect_material_expressions(inv100, "", world_m, "B")

    time_node = mel.create_material_expression(mat, unreal.MaterialExpressionTime, -1280, 480)

    # Layer A wave UV = world_m * WaveScale0 + Time * (0.04, 0.025)
    scale0 = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -1120, 120)
    scale0.set_editor_property("parameter_name", "WaveScale0")
    scale0.set_editor_property("default_value", 0.09)
    uv0_base = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -940, 180)
    mel.connect_material_expressions(world_m, "", uv0_base, "A")
    mel.connect_material_expressions(scale0, "", uv0_base, "B")

    spd0 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant2Vector, -1120, 420)
    spd0.set_editor_property("r", 0.035)
    spd0.set_editor_property("g", 0.022)
    off0 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -940, 420)
    mel.connect_material_expressions(spd0, "", off0, "A")
    mel.connect_material_expressions(time_node, "", off0, "B")

    uv0 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -780, 240)
    mel.connect_material_expressions(uv0_base, "", uv0, "A")
    mel.connect_material_expressions(off0, "", uv0, "B")

    # Layer B wave UV = world_m * WaveScale1 + Time * (-0.028, 0.031)
    scale1 = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -1120, 560)
    scale1.set_editor_property("parameter_name", "WaveScale1")
    scale1.set_editor_property("default_value", 0.14)
    uv1_base = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -940, 560)
    mel.connect_material_expressions(world_m, "", uv1_base, "A")
    mel.connect_material_expressions(scale1, "", uv1_base, "B")

    spd1 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant2Vector, -1120, 680)
    spd1.set_editor_property("r", -0.028)
    spd1.set_editor_property("g", 0.031)
    off1 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -940, 680)
    mel.connect_material_expressions(spd1, "", off1, "A")
    mel.connect_material_expressions(time_node, "", off1, "B")

    uv1 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -780, 580)
    mel.connect_material_expressions(uv1_base, "", uv1, "A")
    mel.connect_material_expressions(off1, "", uv1, "B")

    norm0 = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -600, 220)
    set_linear_tex_param(norm0, "WaterNormalTex")
    mel.connect_material_expressions(uv0, "", norm0, "Coordinates")

    norm1 = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -600, 520)
    set_linear_tex_param(norm1, "WaterNormalTex")
    mel.connect_material_expressions(uv1, "", norm1, "Coordinates")

    n_avg = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -380, 360)
    n_avg.set_editor_property("const_alpha", 0.5)
    mel.connect_material_expressions(norm0, "RGB", n_avg, "A")
    mel.connect_material_expressions(norm1, "RGB", n_avg, "B")

    # Add a fine ripple band without changing the two stock wave scales.
    # Sampling the same mipmapped normal keeps the fine detail filtered at distance.
    detail_frequency = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -780, 780)
    detail_frequency.set_editor_property("r", 4.0)
    detail_uv = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -600, 740)
    mel.connect_material_expressions(uv1, "", detail_uv, "A")
    mel.connect_material_expressions(detail_frequency, "", detail_uv, "B")

    detail_normal = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -410, 740)
    set_linear_tex_param(detail_normal, "WaterNormalTex")
    mel.connect_material_expressions(detail_uv, "", detail_normal, "Coordinates")

    ripple_blend = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -240, 610)
    ripple_blend.set_editor_property("const_alpha", 0.24)
    mel.connect_material_expressions(n_avg, "", ripple_blend, "A")
    mel.connect_material_expressions(detail_normal, "RGB", ripple_blend, "B")

    # Derive normal from RG * 2 - 1, scaled by NormalStrength
    n_rg = mel.create_material_expression(mat, unreal.MaterialExpressionComponentMask, -220, 360)
    n_rg.set_editor_property("r", True)
    n_rg.set_editor_property("g", True)
    n_rg.set_editor_property("b", False)
    n_rg.set_editor_property("a", False)
    mel.connect_material_expressions(ripple_blend, "", n_rg, "")

    c2 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -220, 460)
    c2.set_editor_property("r", 2.0)
    n_m2 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -80, 360)
    mel.connect_material_expressions(n_rg, "", n_m2, "A")
    mel.connect_material_expressions(c2, "", n_m2, "B")

    cm1 = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -80, 460)
    cm1.set_editor_property("r", -1.0)
    n_s1 = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, 60, 360)
    mel.connect_material_expressions(n_m2, "", n_s1, "A")
    mel.connect_material_expressions(cm1, "", n_s1, "B")

    n_str = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, 60, 470)
    n_str.set_editor_property("parameter_name", "NormalStrength")
    n_str.set_editor_property("default_value", 0.45)
    n_scaled = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, 200, 360)
    mel.connect_material_expressions(n_s1, "", n_scaled, "A")
    mel.connect_material_expressions(n_str, "", n_scaled, "B")

    n_der = mel.create_material_expression(mat, unreal.MaterialExpressionDeriveNormalZ, 340, 360)
    mel.connect_material_expressions(n_scaled, "", n_der, "InXY")
    mel.connect_material_property(n_der, "", unreal.MaterialProperty.MP_NORMAL)

    # Fresnel + Depth-driven Shallow/Deep water color & transparency
    fresnel = mel.create_material_expression(mat, unreal.MaterialExpressionFresnel, -420, -240)
    fresnel.set_editor_property("exponent", 3.8)
    fresnel.set_editor_property("base_reflect_fraction", 0.04)

    depth_dist = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -900, -440)
    depth_dist.set_editor_property("parameter_name", "DepthFadeDist")
    depth_dist.set_editor_property("default_value", 220.0)

    depth_fade = mel.create_material_expression(mat, unreal.MaterialExpressionDepthFade, -680, -440)
    depth_fade.set_editor_property("opacity_default", 1.0)
    depth_fade.set_editor_property("fade_distance_default", 220.0)
    mel.connect_material_expressions(depth_dist, "", depth_fade, "FadeDistance")

    deep_col = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, -640, -340)
    deep_col.set_editor_property("parameter_name", "DeepColor")
    deep_col.set_editor_property("default_value", unreal.LinearColor(0.03, 0.10, 0.14, 1.0))

    surf_col = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, -640, -140)
    surf_col.set_editor_property("parameter_name", "SurfaceColor")
    surf_col.set_editor_property("default_value", unreal.LinearColor(0.14, 0.28, 0.34, 1.0))

    col_lerp = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -200, -240)
    mel.connect_material_expressions(surf_col, "RGB", col_lerp, "A")
    mel.connect_material_expressions(deep_col, "RGB", col_lerp, "B")
    mel.connect_material_expressions(depth_fade, "", col_lerp, "Alpha")
    # Limit the diffuse response under bright sky lighting. Depth and the
    # shoreline mask still expose the terrain under shallow water.
    tint_gain = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -190, -150)
    tint_gain.set_editor_property("r", 0.60)
    tinted_water = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, 20, -230)
    mel.connect_material_expressions(col_lerp, "", tinted_water, "A")
    mel.connect_material_expressions(tint_gain, "", tinted_water, "B")
    mel.connect_material_property(tinted_water, "", unreal.MaterialProperty.MP_BASE_COLOR)

    # Natural water surface response (non-metallic dielectric; roughness/specular tunable for indoor caves vs sky)
    c_met = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -180, -40)
    c_met.set_editor_property("r", 0.0)
    mel.connect_material_property(c_met, "", unreal.MaterialProperty.MP_METALLIC)

    c_spec = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -180, 40)
    c_spec.set_editor_property("parameter_name", "WaterSpecular")
    c_spec.set_editor_property("default_value", 0.42)
    mel.connect_material_property(c_spec, "", unreal.MaterialProperty.MP_SPECULAR)

    c_rough = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -180, 120)
    c_rough.set_editor_property("parameter_name", "WaterRoughness")
    c_rough.set_editor_property("default_value", 0.18)
    mel.connect_material_property(c_rough, "", unreal.MaterialProperty.MP_ROUGHNESS)

    # Shoreline alpha mask (UV0) * soft shore contact DepthFade * depth/Fresnel-driven opacity
    mask_tex = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -720, 820)
    set_linear_tex_param(mask_tex, "WaterMaskTex")

    shore_fade = mel.create_material_expression(mat, unreal.MaterialExpressionDepthFade, -720, 680)
    shore_fade.set_editor_property("opacity_default", 1.0)
    shore_fade.set_editor_property("fade_distance_default", 42.0)

    c_dscale = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -640, 560)
    c_dscale.set_editor_property("r", 0.92)
    depth_w = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -500, 560)
    mel.connect_material_expressions(depth_fade, "", depth_w, "A")
    mel.connect_material_expressions(c_dscale, "", depth_w, "B")

    c_fscale = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -640, 620)
    # Shallow shoreline water should not become opaque at low camera angles.
    c_fscale.set_editor_property("r", 0.35)
    fres_w = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -500, 620)
    mel.connect_material_expressions(fresnel, "", fres_w, "A")
    mel.connect_material_expressions(c_fscale, "", fres_w, "B")

    vis_max = mel.create_material_expression(mat, unreal.MaterialExpressionMax, -360, 600)
    mel.connect_material_expressions(depth_w, "", vis_max, "A")
    mel.connect_material_expressions(fres_w, "", vis_max, "B")

    min_op = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -460, 720)
    min_op.set_editor_property("parameter_name", "MinOpacity")
    min_op.set_editor_property("default_value", 0.18)

    max_op = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, -460, 800)
    max_op.set_editor_property("parameter_name", "MaxOpacity")
    max_op.set_editor_property("default_value", 0.70)

    op_lerp = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -220, 740)
    mel.connect_material_expressions(min_op, "", op_lerp, "A")
    mel.connect_material_expressions(max_op, "", op_lerp, "B")
    mel.connect_material_expressions(vis_max, "", op_lerp, "Alpha")

    mask_shore = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -220, 860)
    mel.connect_material_expressions(mask_tex, "R", mask_shore, "A")
    mel.connect_material_expressions(shore_fade, "", mask_shore, "B")

    op_mul = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -40, 800)
    mel.connect_material_expressions(mask_shore, "", op_mul, "A")
    mel.connect_material_expressions(op_lerp, "", op_mul, "B")
    mel.connect_material_property(op_mul, "", unreal.MaterialProperty.MP_OPACITY)

    mel.recompile_material(mat)
    unreal.EditorAssetLibrary.save_loaded_asset(mat, False)
    unreal.log(f"Created and saved {mat_path}")


def build_albion_particle_material(name, additive=False):
    """Unlit two-sided 2D particle billboard material (alpha or additive)."""
    mat, mat_path = get_or_create_material(name)
    mat.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
    mat.set_editor_property("two_sided", True)
    if additive:
        mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_ADDITIVE)
    else:
        mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_TRANSLUCENT)

    tex_param = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -640, -140)
    tex_param.set_editor_property("parameter_name", "ParticleTex")
    if default_white:
        tex_param.set_editor_property("texture", default_white)

    vc = mel.create_material_expression(mat, unreal.MaterialExpressionVertexColor, -640, 120)

    mul_rgb = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -340, -80)
    mel.connect_material_expressions(tex_param, "RGB", mul_rgb, "A")
    mel.connect_material_expressions(vc, "RGB", mul_rgb, "B")

    mul_a = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -340, 140)
    mel.connect_material_expressions(tex_param, "A", mul_a, "A")
    mel.connect_material_expressions(vc, "A", mul_a, "B")

    if additive:
        mul_pre = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -120, -20)
        mel.connect_material_expressions(mul_rgb, "", mul_pre, "A")
        mel.connect_material_expressions(mul_a, "", mul_pre, "B")
        mel.connect_material_property(mul_pre, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)
        mel.connect_material_property(mul_a, "", unreal.MaterialProperty.MP_OPACITY)
    else:
        mel.connect_material_property(mul_rgb, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)
        mel.connect_material_property(mul_a, "", unreal.MaterialProperty.MP_OPACITY)

    mel.recompile_material(mat)
    unreal.EditorAssetLibrary.save_loaded_asset(mat, False)
    unreal.log(f"Created and saved {mat_path} (additive={additive})")


def build_albion_item_preview_material():
    """Translucent UI material for 3D item preview render target (SCS_SceneColorHDR linear RGB + inverted opacity alpha)."""
    mat, mat_path = get_or_create_material("M_AlbionItemPreview")
    mat.set_editor_property("material_domain", unreal.MaterialDomain.MD_UI)
    mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_TRANSLUCENT)

    tex_param = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -960, -80)
    set_linear_tex_param(tex_param, "PreviewTex")

    # Mild exposure gain (1.35x) + Reinhard filmic tone curve + sRGB gamma (1/2.2)
    c_exp = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -740, -180)
    c_exp.set_editor_property("r", 1.35)
    mul_exp = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -580, -120)
    mel.connect_material_expressions(tex_param, "RGB", mul_exp, "A")
    mel.connect_material_expressions(c_exp, "", mul_exp, "B")

    c_one = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -580, -20)
    c_one.set_editor_property("r", 1.0)
    add_one = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -420, -60)
    mel.connect_material_expressions(mul_exp, "", add_one, "A")
    mel.connect_material_expressions(c_one, "", add_one, "B")

    div_tm = mel.create_material_expression(mat, unreal.MaterialExpressionDivide, -260, -120)
    mel.connect_material_expressions(mul_exp, "", div_tm, "A")
    mel.connect_material_expressions(add_one, "", div_tm, "B")

    c_gamma = mel.create_material_expression(mat, unreal.MaterialExpressionConstant, -260, -20)
    c_gamma.set_editor_property("r", 0.4545)
    pow_srgb = mel.create_material_expression(mat, unreal.MaterialExpressionPower, -100, -100)
    mel.connect_material_expressions(div_tm, "", pow_srgb, "Base")
    mel.connect_material_expressions(c_gamma, "", pow_srgb, "Exp")
    mel.connect_material_property(pow_srgb, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    # SCS_SceneColorHDR stores inverted opacity in alpha (1 = background, 0 = opaque mesh)
    inv_a = mel.create_material_expression(mat, unreal.MaterialExpressionOneMinus, -320, 140)
    mel.connect_material_expressions(tex_param, "A", inv_a, "")
    clamp_a = mel.create_material_expression(mat, unreal.MaterialExpressionClamp, -140, 140)
    clamp_a.set_editor_property("min_default", 0.0)
    clamp_a.set_editor_property("max_default", 1.0)
    mel.connect_material_expressions(inv_a, "", clamp_a, "")
    mel.connect_material_property(clamp_a, "", unreal.MaterialProperty.MP_OPACITY)

    mel.recompile_material(mat)
    unreal.EditorAssetLibrary.save_loaded_asset(mat, False)
    unreal.log(f"Created and saved {mat_path}")


build_albion_surface_material("M_AlbionLit", masked=False)
build_albion_surface_material("M_AlbionMasked", masked=True)
build_albion_surface_material("M_AlbionLitFade", masked=False, fade=True)
build_albion_surface_material("M_AlbionMaskedFade", masked=True, fade=True)
build_albion_terrain_material()
build_albion_water_material()
build_albion_particle_material("M_AlbionParticleAlpha", additive=False)
build_albion_particle_material("M_AlbionParticleAdd", additive=True)
build_albion_item_preview_material()
