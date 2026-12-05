precision mediump float;
varying vec2 v_tex;
uniform sampler2D u_y;
uniform sampler2D u_cb;
uniform sampler2D u_cr;
void main()
{
	float y = (texture2D(u_y, v_tex).r - 0.0625) * 1.164;
	float cb = texture2D(u_cb, v_tex).r - 0.5;
	float cr = texture2D(u_cr, v_tex).r - 0.5;
	gl_FragColor = vec4(y + 1.596*cr, y - 0.391*cb - 0.813*cr, y + 2.018*cb, 1.0);
}
