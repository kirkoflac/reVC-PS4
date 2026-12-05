#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
varying vec2 v_tex;
uniform sampler2D u_tex;
uniform vec2 u_texel;
void main()
{
	vec3 luma = vec3(0.299, 0.587, 0.114);
	vec3 rgbNW = texture2D(u_tex, v_tex + vec2(-1.0, -1.0)*u_texel).rgb;
	vec3 rgbNE = texture2D(u_tex, v_tex + vec2( 1.0, -1.0)*u_texel).rgb;
	vec3 rgbSW = texture2D(u_tex, v_tex + vec2(-1.0,  1.0)*u_texel).rgb;
	vec3 rgbSE = texture2D(u_tex, v_tex + vec2( 1.0,  1.0)*u_texel).rgb;
	vec3 rgbM = texture2D(u_tex, v_tex).rgb;
	float lNW = dot(rgbNW, luma);
	float lNE = dot(rgbNE, luma);
	float lSW = dot(rgbSW, luma);
	float lSE = dot(rgbSE, luma);
	float lM = dot(rgbM, luma);
	float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
	float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
	if(lMax - lMin < max(0.0312, lMax*0.125)){
		gl_FragColor = vec4(rgbM, 1.0);
		return;
	}
	vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
	float dirReduce = max((lNW + lNE + lSW + lSE)*(0.25/8.0), 1.0/128.0);
	float rcpDirMin = 1.0/(min(abs(dir.x), abs(dir.y)) + dirReduce);
	dir = clamp(dir*rcpDirMin, vec2(-8.0), vec2(8.0))*u_texel;
	vec3 rgbA = 0.5*(texture2D(u_tex, v_tex + dir*(1.0/3.0 - 0.5)).rgb +
	                 texture2D(u_tex, v_tex + dir*(2.0/3.0 - 0.5)).rgb);
	vec3 rgbB = rgbA*0.5 + 0.25*(texture2D(u_tex, v_tex - dir*0.5).rgb +
	                             texture2D(u_tex, v_tex + dir*0.5).rgb);
	float lB = dot(rgbB, luma);
	gl_FragColor = vec4((lB < lMin || lB > lMax) ? rgbA : rgbB, 1.0);
}
