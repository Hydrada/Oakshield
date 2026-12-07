"""
Unreal Engine 5.7 Editor Python Import Script for Fable II Exported Assets.

Usage (in Unreal Editor Python console or via UnrealEditor-Cmd.exe -ExecutePythonScript):
    py "<repo>/UnrealHost/Scripts/ImportAlbionAssets.py" --export-dir "<your export folder>" --dest "/Game/FableII"

What it does:
  1. Reads <export-dir>/manifest.json.
  2. Imports exported models (.glb) into <dest>/Models/... (with textures automatically
     imported or matched from <export-dir>/textures/...).
  3. Builds a rig_<Key1> -> USkeleton map from the imported skeletal meshes.
  4. Imports exported animations (.glb) into <dest>/Animations/<rig>/... targeting the
     shared USkeleton for each rig so animations share one skeleton asset per rig.
  5. Logs a summary of imported static meshes, skeletal meshes, skeletons, and animations.
"""

import argparse
import json
import os
import posixpath
import sys

try:
    import unreal
except ImportError:
    print("This script must be run inside the Unreal Engine 5.7 Editor Python environment.")
    sys.exit(1)


def to_ue_package_dir(dest_root: str, rel_file_path: str) -> str:
    rel_dir = os.path.dirname(rel_file_path).replace("\\", "/").strip("/")
    if not rel_dir:
        return dest_root.rstrip("/")
    parts = [p.replace(" ", "_").replace(".", "_") for p in rel_dir.split("/") if p]
    return posixpath.join(dest_root.rstrip("/"), *parts)


def import_glb(abs_path: str, dest_path: str, target_skeleton=None, is_animation_only: bool = False):
    task = unreal.AssetImportTask()
    task.filename = abs_path
    task.destination_path = dest_path
    task.automated = True
    task.replace_existing = True
    task.save = False

    # Configure Interchange pipeline if available in UE 5.7
    try:
        pipeline = unreal.InterchangeGenericAssetsPipeline()
        if hasattr(pipeline, "mesh_pipeline"):
            mesh_pipe = pipeline.mesh_pipeline
            if target_skeleton is not None and hasattr(mesh_pipe, "skeleton"):
                mesh_pipe.skeleton = target_skeleton
            if is_animation_only and hasattr(mesh_pipe, "import_skeletal_meshes"):
                mesh_pipe.import_skeletal_meshes = False
        if hasattr(pipeline, "animation_pipeline"):
            anim_pipe = pipeline.animation_pipeline
            if hasattr(anim_pipe, "import_animations"):
                anim_pipe.import_animations = True
        task.options = pipeline
    except Exception:
        # Fallback to default Interchange glTF import options
        pass

    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
    return list(task.imported_object_paths) if task.imported_object_paths else []


def find_skeleton_in_imported(imported_paths):
    for obj_path in imported_paths:
        asset = unreal.EditorAssetLibrary.load_asset(obj_path)
        if isinstance(asset, unreal.Skeleton):
            return asset
        if isinstance(asset, unreal.SkeletalMesh):
            skel = asset.get_editor_property("skeleton")
            if skel is not None:
                return skel
    return None


def main(argv=None):
    parser = argparse.ArgumentParser(description="Import Fable II exported glTF assets into UE 5.7")
    parser.add_argument("--export-dir", required=True, help="Root export directory containing manifest.json")
    parser.add_argument("--dest", default="/Game/FableII", help="Destination Unreal content path")
    parser.add_argument("--save", action="store_true", help="Save imported packages after import")
    args = parser.parse_args(argv)

    export_dir = os.path.abspath(args.export_dir)
    manifest_path = os.path.join(export_dir, "manifest.json")
    if not os.path.isfile(manifest_path):
        unreal.log_error(f"[AlbionImport] manifest.json not found at {manifest_path}")
        return

    with open(manifest_path, "r", encoding="utf-8") as f:
        manifest = json.load(f)

    models = manifest.get("models", [])
    animations = manifest.get("animations", [])
    rig_skeletons = {}

    imported_models = 0
    imported_anims = 0

    unreal.log(f"[AlbionImport] Importing {len(models)} model(s) from {export_dir} -> {args.dest}")
    for m in models:
        rel_glb = m.get("outputPath", "")
        abs_glb = os.path.join(export_dir, rel_glb.replace("/", os.sep))
        if not os.path.isfile(abs_glb):
            continue

        rig_tag = m.get("animationRig", "")
        shared_skel = rig_skeletons.get(rig_tag) if rig_tag else None
        dest_pkg = to_ue_package_dir(args.dest, rel_glb)
        imported = import_glb(abs_glb, dest_pkg, target_skeleton=shared_skel, is_animation_only=False)
        if imported:
            imported_models += 1
            if rig_tag and rig_tag not in rig_skeletons:
                skel = find_skeleton_in_imported(imported)
                if skel is not None:
                    rig_skeletons[rig_tag] = skel
                    unreal.log(f"[AlbionImport] Registered shared skeleton for {rig_tag}: {skel.get_path_name()}")

    unreal.log(f"[AlbionImport] Importing {len(animations)} animation(s) across {len(rig_skeletons)} skeleton rig(s)")
    for a in animations:
        rel_glb = a.get("outputPath", "")
        abs_glb = os.path.join(export_dir, rel_glb.replace("/", os.sep))
        if not os.path.isfile(abs_glb):
            continue

        rig_tag = a.get("animationRig", "")
        shared_skel = rig_skeletons.get(rig_tag)
        dest_pkg = to_ue_package_dir(args.dest, rel_glb)
        imported = import_glb(abs_glb, dest_pkg, target_skeleton=shared_skel, is_animation_only=True)
        if imported:
            imported_anims += 1

    if args.save:
        unreal.EditorAssetLibrary.save_directory(args.dest, only_if_is_dirty=True, recursive=True)

    unreal.log(
        f"[AlbionImport] Done: models={imported_models}/{len(models)}, "
        f"animations={imported_anims}/{len(animations)}, sharedRigs={len(rig_skeletons)}"
    )


if __name__ == "__main__":
    main()
