using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using Microsoft.Extensions.Logging.Abstractions;
using VRCFaceTracking;
using VRCFaceTracking.Core.Params.Expressions;

int port=9199;
Environment.SetEnvironmentVariable("VPE_VRCFT_PORT",port.ToString());
var m=new VpeBridgeModule.VpeBridgeModule { Logger=NullLogger.Instance };
void Assert(bool ok,string name) { if (!ok) throw new Exception(name); }
Assert(!m.Initialize(false,true).eyeSuccess,"eye slot unavailable");
Assert(m.Initialize(true,true)==(true,false),"eye only");
if (args.Contains("--host")) {
    Console.WriteLine("Ready");
    var until=Environment.TickCount64+45000;
    while (Environment.TickCount64<until) m.Update();
    m.Teardown();
    return;
}
using var tx=new UdpClient(AddressFamily.InterNetwork);
tx.Connect(IPAddress.Loopback,port);
var eye=UnifiedTracking.Data.Eye;
var shapes=UnifiedTracking.Data.Shapes;
shapes[4].Weight=.45f;
byte[] p=new byte[56];
"VPE1"u8.CopyTo(p);
void Send(uint mask,params float[] values) {
    BinaryPrimitives.WriteUInt32LittleEndian(p.AsSpan(4),mask);
    for (int i=0;i<values.Length;i++)
        BinaryPrimitives.WriteSingleLittleEndian(p.AsSpan(8+i*4),values[i]);
    tx.Send(p,p.Length);
    m.Update();
}
Send(4095,.6f,.2f,.15f,3.8f,.3f,.6f,-.5f,.3f,.95f,4.2f,.5f,.2f);
Assert(eye.Left.Gaze.x==.6f && eye.Right.Gaze.x==-.5f,"gaze");
Assert(eye.Left.Openness==.15f && eye.Right.Openness==.95f,"wink");
Assert(eye.Left.PupilDiameter_MM==3.8f && eye.Right.PupilDiameter_MM==4.2f,"pupils");
Assert(shapes[(int)UnifiedExpressions.EyeWideLeft].Weight==.3f && shapes[(int)UnifiedExpressions.EyeSquintRight].Weight==.2f,"shapes");
Assert(shapes[4].Weight==.45f,"unrelated shapes");
Send(4095,float.NaN);
Send(3,1,1);
Send(1,.2f);
Assert(eye.Left.Gaze.x==.6f,"invalid packets");
tx.Send("VPE1?"u8.ToArray(),5);
m.Update();
tx.Client.ReceiveTimeout=1000;
IPEndPoint? remote=null;
Assert(System.Text.Encoding.ASCII.GetString(tx.Receive(ref remote))=="VPE1 1 1 1","handshake");
Thread.Sleep(550);
Send(4,0,0,.4f);
Assert(eye.Left.Openness==.4f && eye.Right.Openness==1 && eye.Left.Gaze.x==0 && eye.Right.PupilDiameter_MM==0,"independent expiry");
Assert(shapes[(int)UnifiedExpressions.EyeWideLeft].Weight==0 && shapes[4].Weight==.45f,"shape expiry");
m.Teardown();
Assert(m.Initialize(true,false).eyeSuccess,"restart");
m.Update();
Assert(eye.Left.Openness==1,"clean restart");
m.Teardown();
Console.WriteLine("VPE1 module tests passed.");
