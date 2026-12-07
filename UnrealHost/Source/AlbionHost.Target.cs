using UnrealBuildTool;

public class AlbionHostTarget : TargetRules
{
    public AlbionHostTarget(TargetInfo target) : base(target)
    {
        Type = TargetType.Game;
        DefaultBuildSettings = BuildSettingsVersion.V6;
        IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_7;
        ExtraModuleNames.Add("AlbionHost");
    }
}
