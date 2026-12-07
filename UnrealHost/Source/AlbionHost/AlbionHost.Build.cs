using UnrealBuildTool;

public class AlbionHost : ModuleRules
{
    public AlbionHost(ReadOnlyTargetRules target) : base(target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        PublicDependencyModuleNames.AddRange(new[]
        {
            "Core",
            "CoreUObject",
            "Engine",
            "InputCore",
            "ProceduralMeshComponent",
            "AudioMixer",
        });

        PrivateDependencyModuleNames.AddRange(new[]
        {
            "ApplicationCore",
            "ImageWriteQueue",
            "Json",
            "MeshDescription",
            "StaticMeshDescription",
            "Slate",
            "SlateCore",
            "RenderCore",
            "RHI",
            "SignalProcessing",
        });

        AddEngineThirdPartyPrivateStaticDependencies(target, "zlib");
    }
}
