#ifdef VERTEX
attribute vec4 a_position;
attribute vec4 a_color;
attribute vec4 a_texcoord;
uniform mat4 u_mvp;
uniform mat4 u_texmat;
uniform vec4 u_color;
uniform vec4 u_flags;
varying vec4 v_color;
varying vec2 v_uv;
void main()
{
    gl_Position = u_mvp * a_position;
    v_color = mix(u_color, a_color, u_flags.x);
    v_uv = (u_texmat * vec4(a_texcoord.xy, 0.0, 1.0)).xy;
}
#endif
#ifdef FRAGMENT
uniform sampler2D u_tex;
uniform vec4 u_alpha;
varying vec4 v_color;
varying vec2 v_uv;
void main()
{
    vec4 c = v_color * texture2D(u_tex, v_uv);
    if (u_alpha.x > 0.5) {
        float d = c.a - u_alpha.y;
        float f = u_alpha.z;
        bool pass = f < 0.5 ? false : f < 1.5 ? d < 0.0 : f < 2.5 ? d == 0.0 : f < 3.5 ? d <= 0.0 :
                    f < 4.5 ? d > 0.0 : f < 5.5 ? d != 0.0 : f < 6.5 ? d >= 0.0 : true;
        if (!pass)
            discard;
    }
    gl_FragColor = c;
}
#endif
