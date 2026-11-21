attribute vec4 vertex;
uniform vec4 uvOffsetAndScale;
varying vec2 uv;
void main() {
    gl_Position = vec4(vertex.xy, 0.0, 1.0);
    uv = uvOffsetAndScale.xy + vertex.zw * uvOffsetAndScale.zw;
}
//=====FS=====
precision mediump float;
varying vec2 uv;
uniform sampler2D tex;
void main() { gl_FragColor = texture2D(tex, uv); }
