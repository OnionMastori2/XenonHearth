// Text, menus, border.
sampler2D s : register(s0);
float4 main(float2 t : TEXCOORD0, float4 c : COLOR) : COLOR {
 return tex2D(s, t) * c; }
