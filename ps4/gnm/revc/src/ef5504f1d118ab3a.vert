attribute vec3 in_pos;
uniform mat4 u_world;
uniform mat4 u_view;
uniform mat4 u_proj;
varying vec4 v_color;
varying vec4 v_envColor;
varying vec4 v_reflcolor;
varying vec2 v_tex0;
varying vec2 v_tex1;
varying vec3 v_normal;
varying vec3 v_light;
varying float v_fog;
void main() {
    vec4 world = u_world * vec4(in_pos, 1.0);
    vec4 view = u_view * world;
    gl_Position = u_proj * view;
    v_color = vec4(1.0);
    v_envColor = vec4(0.0);
    v_reflcolor = vec4(0.0);
    v_tex0 = vec2(0.0);
    v_tex1 = vec2(0.0);
    v_normal = vec3(0.0, 0.0, 1.0);
    v_light = vec3(0.0, 0.0, 1.0);
    v_fog = 1.0;
}
