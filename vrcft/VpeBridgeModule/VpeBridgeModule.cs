using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using Microsoft.Extensions.Logging;
using VRCFaceTracking;
using VRCFaceTracking.Core.Library;
using VRCFaceTracking.Core.Params.Data;
using VRCFaceTracking.Core.Params.Expressions;
using VRCFaceTracking.Core.Types;

namespace VpeBridgeModule;

public sealed class VpeBridgeModule : ExtTrackingModule
{
    private readonly object gate = new();
    private UdpClient? udp;
    private readonly float[] data = new float[12];
    private readonly long[] expires = new long[12];
    private long frames, gaze, lids, nextLog;
    public override (bool SupportsEye, bool SupportsExpression) Supported => (true, false);

    public override (bool eyeSuccess, bool expressionSuccess) Initialize(bool eyeAvailable, bool expressionAvailable)
    {
        ModuleInformation = new ModuleMetadata {
            Name = "VIVE Pro Eye (Linux SRanipal bridge)", StaticImages = new List<Stream>()
        };
        lock (gate)
        {
            if (!eyeAvailable || udp != null) return (false,false);
            var configured = Environment.GetEnvironmentVariable("VPE_VRCFT_PORT") ?? "9100";
            if (!int.TryParse(configured,out int port) || port is <1024 or >65535 or 9000 or 9001)
            {
                Logger.LogError("Invalid VPE_VRCFT_PORT. Use 9100.");
                return (false,false);
            }
            try { udp = new UdpClient(new IPEndPoint(IPAddress.Loopback,port)); }
            catch (SocketException e)
            {
                Logger.LogError($"Cannot listen on 127.0.0.1:{port} ({e.SocketErrorCode}).");
                return (false,false);
            }
            Array.Fill(expires,long.MinValue);
            frames=gaze=lids=0;
            nextLog=Environment.TickCount64+10000;
            Logger.LogInformation($"VPE1 ready on 127.0.0.1:{port}. Run Start-VRCFT.sh.");
            return (true,false);
        }
    }

    private void Accept(ReadOnlySpan<byte> packet, long now)
    {
        if (packet.Length!=56 || !packet[..4].SequenceEqual("VPE1"u8)) return;
        uint mask=BinaryPrimitives.ReadUInt32LittleEndian(packet[4..]);
        if (mask==0 || mask>4095 || (mask&3) is 1 or 2 || (mask&192) is 64 or 128) return;
        Span<float> sample=stackalloc float[12];
        for (int i=0;i<12;i++)
        {
            if ((mask & (1u<<i))==0) continue;
            float v=BinaryPrimitives.ReadSingleLittleEndian(packet[(8+4*i)..]);
            if (!float.IsFinite(v)) return;
            int k=i%6;
            if (k<2 ? Math.Abs(v)>1 : k==3 ? v<=0 || v>15 : v<0 || v>1) return;
            if (k==1 && v*v+sample[i-1]*sample[i-1]>1.0001f) return;
            sample[i]=v;
        }
        for (int i=0;i<12;i++)
        {
            if ((mask & (1u<<i))==0) continue;
            data[i]=sample[i];
            expires[i]=now+500;
        }
        if ((mask & 195)!=0) gaze++;
        if ((mask & 260)!=0) lids++;
        if (++frames==1) Logger.LogInformation("VPE1 received its first valid eye frame.");
    }

    private float Read(int i,long now,float fallback=0) => expires[i]>now ? data[i] : fallback;

    public override void Update()
    {
        Thread.Sleep(5);
        lock (gate)
        {
            if (udp==null) return;
            long now=Environment.TickCount64;
            // Drain the local queue on VRCFT's update thread. Bound each batch.
            for (int n=0;n<64 && udp.Client.Poll(0,SelectMode.SelectRead);n++)
            {
                IPEndPoint? remote=null;
                try
                {
                    var packet=udp.Receive(ref remote);
                    if (remote==null || !IPAddress.IsLoopback(remote.Address)) continue;
                    if (packet.AsSpan().SequenceEqual("VPE1?"u8))
                    {
                        byte[] reply=System.Text.Encoding.ASCII.GetBytes($"VPE1 {frames} {gaze} {lids}");
                        udp.Send(reply,reply.Length,remote);
                    }
                    else Accept(packet,now);
                }
                catch (SocketException) { break; }
            }
            var eye=UnifiedTracking.Data.Eye;
            eye.Left.Gaze=new Vector2(Read(0,now),Read(1,now));
            eye.Right.Gaze=new Vector2(Read(6,now),Read(7,now));
            eye.Left.Openness=Read(2,now,1);
            eye.Right.Openness=Read(8,now,1);
            eye.Left.PupilDiameter_MM=Read(3,now);
            eye.Right.PupilDiameter_MM=Read(9,now);
            var shapes=UnifiedTracking.Data.Shapes;
            shapes[(int)UnifiedExpressions.EyeWideLeft].Weight=Read(4,now);
            shapes[(int)UnifiedExpressions.EyeWideRight].Weight=Read(10,now);
            shapes[(int)UnifiedExpressions.EyeSquintLeft].Weight=Read(5,now);
            shapes[(int)UnifiedExpressions.EyeSquintRight].Weight=Read(11,now);
            if (now>=nextLog)
            {
                nextLog=now+10000;
                Logger.LogInformation($"VPE1 frames {frames}, gaze {gaze}, eyelids {lids}.");
            }
        }
    }

    public override void Teardown()
    {
        lock (gate) { udp?.Dispose(); udp=null; }
    }
}
