#version 100
#define GL2
#define texture texture2D
#define VSIN(index) attribute
#define VSOUT varying
#define FSIN varying
#define FRAGCOLOR(c) (gl_FragColor = c)
precision highp float;
precision highp int;
#ifdef USE_UBOS
layout(std140) uniform State
{
	vec2 u_alphaRef;
	vec4  u_fogData;
	vec4  u_fogColor;
};
#else
uniform vec4 u_alphaRef;
uniform vec4  u_fogData;
uniform vec4  u_fogColor;
#endif
#define u_fogStart (u_fogData.x)
#define u_fogEnd (u_fogData.y)
#define u_fogRange (u_fogData.z)
#define u_fogDisable (u_fogData.w)
#ifndef GL2
out vec4 fragColor;
#endif
void DoAlphaTest(float a)
{
#ifndef NO_ALPHATEST
	if(a < u_alphaRef.x || a >= u_alphaRef.y)
		discard;
#endif
}
uniform sampler2D tex0;
uniform vec4 u_reflProps;
#define glossMult (u_reflProps.x)
FSIN vec3 v_normal;
FSIN vec3 v_light;
FSIN vec2 v_tex0;
FSIN float v_fog;
void
main(void)
{
	vec4 color = texture(tex0, vec2(v_tex0.x, 1.0-v_tex0.y));
	vec3 n = 2.0*v_normal-1.0;            // unpack
	vec3 v = 2.0*v_light-1.0;             //
	float s = dot(n, v);
	color = s*s*s*s*s*s*s*s*color*v_fog*glossMult;
	DoAlphaTest(color.a);
	FRAGCOLOR(color);
}
