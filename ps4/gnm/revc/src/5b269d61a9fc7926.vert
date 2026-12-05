attribute vec2 a_pos;
uniform vec2 u_scale;
uniform vec2 u_texScale;
varying vec2 v_tex;
void main()
{
	v_tex = vec2(a_pos.x*0.5 + 0.5, 0.5 - a_pos.y*0.5) * u_texScale;
	gl_Position = vec4(a_pos*u_scale, 0.0, 1.0);
}
