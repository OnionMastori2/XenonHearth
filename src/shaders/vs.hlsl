// Rectangles: position in 1280x720 pixels (xy) and texture coordinate (zw).
struct I { float4 p : POSITION; float4 c : COLOR; };
struct O { float4 p : POSITION; float2 t : TEXCOORD0; float4 c : COLOR; };
O main(I i) { O o; o.p = float4(i.p.x / 640.0 - 1.0, 1.0 - i.p.y / 360.0, 0.0, 1.0); o.t = i.p.zw; o.c = i.c; return o; }
