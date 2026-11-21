attribute vec4 in_POSITION0;
attribute vec4 in_COLOR0;
attribute vec2 in_TEXCOORD0;
uniform vec4 hlslcc_mtx4x4unity_ObjectToWorld[4];
uniform vec4 hlslcc_mtx4x4unity_MatrixVP[4];
uniform vec4 _MainTex_ST;
varying vec4 tint;
varying vec2 uv;
void main() {
    mat4 model = mat4(hlslcc_mtx4x4unity_ObjectToWorld[0], hlslcc_mtx4x4unity_ObjectToWorld[1],
                      hlslcc_mtx4x4unity_ObjectToWorld[2], hlslcc_mtx4x4unity_ObjectToWorld[3]);
    mat4 vp = mat4(hlslcc_mtx4x4unity_MatrixVP[0], hlslcc_mtx4x4unity_MatrixVP[1],
                   hlslcc_mtx4x4unity_MatrixVP[2], hlslcc_mtx4x4unity_MatrixVP[3]);
    gl_Position = vp * model * vec4(in_POSITION0.xyz, 1.0);
    tint = in_COLOR0;
    uv = _MainTex_ST.zw + in_TEXCOORD0 * _MainTex_ST.xy;
}
//=====FS=====
precision mediump float;
uniform sampler2D _MainTex;
varying vec4 tint;
varying vec2 uv;
void main() { gl_FragColor = 2.0 * texture2D(_MainTex, uv) * tint; }
