#ifdef VERTEX
attribute vec4 a_position;
attribute vec4 a_color;
uniform mat4 u_mvp;
uniform vec4 u_color;
uniform vec4 u_flags;
varying vec4 v_color;
void main()
{
    gl_Position = u_mvp * a_position;
    v_color = mix(u_color, a_color, u_flags.x);
}
#endif
#ifdef FRAGMENT
uniform vec4 u_alpha;
varying vec4 v_color;
void main()
{
    vec4 c = v_color;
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
