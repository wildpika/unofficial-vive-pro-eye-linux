// Stand-in for the VRCFT data model. No third-party binaries run in this test.
using Microsoft.Extensions.Logging;
using VRCFaceTracking.Core.Types;
using VRCFaceTracking.Core.Params.Data;
namespace VRCFaceTracking.Core.Types
{
    public record struct Vector2(float x, float y);
    public class ModuleMetadata { public string Name = ""; public List<Stream> StaticImages = new(); }
}
namespace VRCFaceTracking.Core.Library
{
    public abstract class ExtTrackingModule
    {
        public ILogger Logger = null!;
        public ModuleMetadata ModuleInformation = new();
        public abstract (bool SupportsEye, bool SupportsExpression) Supported { get; }
        public abstract (bool eyeSuccess, bool expressionSuccess) Initialize(bool eyeAvailable, bool expressionAvailable);
        public abstract void Update();
        public abstract void Teardown();
    }
}
namespace VRCFaceTracking.Core.Params.Data
{
    public struct EyeData { public Vector2 Gaze; public float Openness, PupilDiameter_MM; }
    public class Eyes { public EyeData Left, Right; }
    public struct Shape { public float Weight; }
}
namespace VRCFaceTracking
{
    public static class UnifiedTracking
    {
        public static class Data
        {
            public static Eyes Eye = new();
            public static Shape[] Shapes = new Shape[5];
        }
    }
}
namespace VRCFaceTracking.Core.Params.Expressions
{
    public enum UnifiedExpressions { EyeSquintRight, EyeSquintLeft, EyeWideRight, EyeWideLeft }
}
