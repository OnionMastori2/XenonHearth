// The game's picture. size: texture size in pixels (xy), output pixels per game pixel (zw).
// mode.x: 1 = sharp pixels, one output pixel of blend between them; 0 = bilinear. mode.y: scanline depth.
// mode.zw: 1 / texture size.
sampler2D s : register(s0);
float4 size : register(c0);
float4 mode : register(c1);
float4 main(float2 t : TEXCOORD0, float4 c : COLOR) : COLOR {

  float2 p = t * size.xy;
  float2 e = floor(p - 0.5) + 0.5;
  float2 k = saturate((p - e - 0.5) * size.zw + 0.5);
  float2 uv = lerp(p, e + k, mode.x) * mode.zw;
  float4 r = tex2D(s, uv);
  float d = frac(p.y) - 0.5;
  r *= 1.0 - mode.y * d * d;
  return r * c;
}
