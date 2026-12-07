using UnrealBuildTool;

public class AlbionHostEditorTarget : TargetRules
{
    public AlbionHostEditorTarget(TargetInfo target) : base(target)
    {
        Type = TargetType.Editor;
        DefaultBuildSettings = BuildSettingsVersion.V6;
        ExtraModuleNames.Add("AlbionHost");
    }
}
