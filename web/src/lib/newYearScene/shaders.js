// 元旦主题首页动画的着色器。发光物先画进 HDR 贴图做光晕扩散,最后一遍再与底图合成:
// 楼群遮挡、水面倒影、烟花照亮楼面都在合成这一步。
// 着色器字符串里不能写中文:会被界面文案提取当成要翻译的文字。

const HEADER = `#version 300 es
precision highp float;
precision highp int;
`;

// 全屏三角形。
export const SCREEN_VERTEX = `${HEADER}
out vec2 v_uv;
void main() {
  vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
  v_uv = p * 0.5 + 0.5;
  gl_Position = vec4(p, 0.0, 1.0);
}
`;

// 一朵烟花一次绘制。每颗火星是一条由 TAIL 段组成的光带,位置是时间的解析式
// (带空气阻力的初速 + 重力),所以不需要逐帧更新任何缓冲。
export const STAR_VERTEX = `${HEADER}
layout(location = 0) in vec4 a_dir;    // xyz unit direction, w random
layout(location = 1) in vec4 a_rand;
uniform vec2 u_view;                   // CSS pixels
uniform vec2 u_origin;
uniform float u_time;
uniform float u_speed;
uniform float u_drag;
uniform float u_gravity;
uniform float u_life;
uniform float u_tail;                  // trail length in seconds
uniform float u_width;
uniform float u_jitter;
uniform float u_shape;                 // 0 sphere, 1 ring
uniform mat3 u_rot;
uniform vec3 u_colorA;
uniform vec3 u_colorB;
uniform float u_change;                // colour change, as a share of the life
uniform float u_glitter;
uniform float u_power;
const float TAIL = 9.0;
out vec3 v_color;
out float v_side;
out float v_cap;

vec2 place(vec3 dir, float speed, float t) {
  float e = (1.0 - exp(-u_drag * t)) / u_drag;
  float fall = u_gravity / u_drag * (t - e);
  float persp = 1.0 / (1.0 - dir.z * 0.12);
  return u_origin + vec2(dir.x, -dir.y) * speed * e * persp + vec2(0.0, fall);
}

void main() {
  float index = float(gl_VertexID / 2);
  float side = float(gl_VertexID % 2) * 2.0 - 1.0;
  vec3 dir = a_dir.xyz;
  if (u_shape > 0.5 && u_shape < 1.5) dir = normalize(vec3(dir.x, dir.y * 0.02, dir.z));
  dir = u_rot * dir;
  float speed = u_speed * (1.0 + (a_dir.w - 0.5) * u_jitter);
  float life = u_life * (0.78 + a_rand.x * 0.34);
  float age = u_time;
  float back = index / TAIL;
  float t = age - back * min(u_tail, age);
  t = max(t, 0.0);
  vec2 p = place(dir, speed, t);
  vec2 q = place(dir, speed, t + 0.012);
  vec2 tangent = q - p;
  float len = length(tangent);
  tangent = len > 1e-4 ? tangent / len : vec2(0.0, 1.0);
  vec2 normal = vec2(-tangent.y, tangent.x);

  float k = clamp(age / life, 0.0, 1.0);
  float fade = pow(max(1.0 - k, 0.0), 1.35) * step(age, life);
  float flick = mix(1.0, 0.35 + 1.3 * step(0.45, fract(sin(floor(age * 24.0 + a_rand.y * 50.0) * 12.9898 + a_rand.z * 78.233) * 43758.5453)), u_glitter * smoothstep(0.25, 0.6, k));
  float tailFade = pow(max(1.0 - back, 0.0), 1.8);
  float changed = smoothstep(u_change - 0.06, u_change + 0.06, k + (a_rand.w - 0.5) * 0.08);
  vec3 color = mix(u_colorA, u_colorB, changed);
  // White-hot at birth; the trail cools to a dim orange.
  float hot = exp(-age * 5.5);
  color = mix(color, vec3(1.0, 0.93, 0.82), hot * 0.85);
  color = mix(color, color * vec3(1.0, 0.55, 0.28), back * 0.75);
  float width = u_width * (1.0 - back * 0.72) * (0.75 + 0.5 * a_rand.y);
  // Every star starts on one point: hold the light back so only a short flash is left.
  float open = mix(0.10, 1.0, smoothstep(0.02, 0.34, age));
  v_color = color * fade * flick * tailFade * u_power * (1.0 + hot * 2.2) * open;
  v_side = side;
  v_cap = index;
  p += normal * side * width * 2.2 + (index < 0.5 ? tangent * width * 1.6 : vec2(0.0));
  vec2 clip = p / u_view * 2.0 - 1.0;
  gl_Position = vec4(clip.x, -clip.y, 0.0, 1.0);
}
`;

export const STAR_FRAGMENT = `${HEADER}
in vec3 v_color;
in float v_side;
in float v_cap;
out vec4 outColor;
void main() {
  float profile = exp(-v_side * v_side * 5.0) * (1.0 - smoothstep(0.7, 1.0, abs(v_side)));
  float cap = smoothstep(0.0, 0.7, v_cap);
  outColor = vec4(v_color * profile * mix(0.7, 1.0, cap), 0.0);
}
`;

// 圆点:升空的弹丸与火花、无人机灯。位置由脚本算好;半径写成负数的是编队,飞在楼群前面,
// 用透明度通道记下这部分光有多少,合成时不被楼群的遮罩挡掉(窄高窗口里楼正好在 2027 后面)。
export const POINT_VERTEX = `${HEADER}
layout(location = 0) in vec4 a_point;  // x, y, radius, light
layout(location = 1) in vec3 a_color;
uniform vec2 u_view;
out vec3 v_color;
out float v_front;
out vec2 v_corner;
void main() {
  vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)) * 2.0 - 1.0;
  v_front = a_point.z < 0.0 ? 1.0 : 0.0;
  v_corner = corner;
  v_color = a_color * a_point.w;
  vec2 clip = (a_point.xy + corner * abs(a_point.z) * 2.4) / u_view * 2.0 - 1.0;
  gl_Position = vec4(clip.x, -clip.y, 0.0, 1.0);
}
`;

export const POINT_FRAGMENT = `${HEADER}
in vec3 v_color;
in float v_front;
in vec2 v_corner;
out vec4 outColor;
void main() {
  float d = length(v_corner) * 2.4;
  float core = exp(-d * d * 1.5);
  vec3 light = v_color * core * (1.0 - smoothstep(1.9, 2.4, d));
  outColor = vec4(light, dot(light, vec3(1.0 / 3.0)) * v_front);
}
`;

// 光晕:逐级缩小再逐级放大(dual filter)。
export const DOWN_FRAGMENT = `${HEADER}
in vec2 v_uv;
uniform sampler2D u_source;
uniform vec2 u_texel;
out vec4 outColor;
void main() {
  vec4 sum = texture(u_source, v_uv) * 4.0;
  sum += texture(u_source, v_uv + u_texel * vec2(1.0, 1.0));
  sum += texture(u_source, v_uv + u_texel * vec2(-1.0, 1.0));
  sum += texture(u_source, v_uv + u_texel * vec2(1.0, -1.0));
  sum += texture(u_source, v_uv + u_texel * vec2(-1.0, -1.0));
  outColor = sum / 8.0;
}
`;

export const UP_FRAGMENT = `${HEADER}
in vec2 v_uv;
uniform sampler2D u_source;
uniform vec2 u_texel;
uniform float u_gain;
out vec4 outColor;
void main() {
  vec4 sum = texture(u_source, v_uv + u_texel * vec2(-2.0, 0.0));
  sum += texture(u_source, v_uv + u_texel * vec2(-1.0, 1.0)) * 2.0;
  sum += texture(u_source, v_uv + u_texel * vec2(0.0, 2.0));
  sum += texture(u_source, v_uv + u_texel * vec2(1.0, 1.0)) * 2.0;
  sum += texture(u_source, v_uv + u_texel * vec2(2.0, 0.0));
  sum += texture(u_source, v_uv + u_texel * vec2(1.0, -1.0)) * 2.0;
  sum += texture(u_source, v_uv + u_texel * vec2(0.0, -2.0));
  sum += texture(u_source, v_uv + u_texel * vec2(-1.0, -1.0)) * 2.0;
  outColor = sum / 12.0 * u_gain;
}
`;

export const COMPOSITE_FRAGMENT = `${HEADER}
in vec2 v_uv;
uniform sampler2D u_lights;
uniform sampler2D u_glow;
uniform sampler2D u_wide;
uniform sampler2D u_photo;
uniform sampler2D u_mask;              // r sky, g water
uniform vec2 u_view;
uniform vec4 u_photoRect;              // x, y, w, h of the artwork in CSS pixels
uniform float u_horizon;               // where the horizon sits in the artwork
uniform float u_time;
uniform float u_dawn;
uniform float u_dawnX;
uniform vec4 u_quiet;                  // title and composer: centre, half width, half height
uniform vec4 u_flash[4];               // bursts in bloom: x, y, radius, light
uniform vec3 u_flashColor[4];
out vec4 outColor;

float hash(vec2 p) {
  p = fract(p * vec2(123.34, 456.21));
  p += dot(p, p + 45.32);
  return fract(p.x * p.y);
}
float noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}
vec3 shoulder(vec3 c) { return 1.0 - exp(-c); }

void main() {
  vec2 px = vec2(v_uv.x, 1.0 - v_uv.y) * u_view;
  vec2 photo = (px - u_photoRect.xy) / u_photoRect.zw;
  vec2 mask = texture(u_mask, photo).rg;
  float sky = mask.r, water = mask.g;
  vec3 base = texture(u_photo, photo).rgb;

  // Dim the lights around the title so the text stays readable.
  vec2 q = max(abs(px - u_quiet.xy) - u_quiet.zw, 0.0) / vec2(120.0, 90.0);
  float quiet = mix(0.42, 1.0, smoothstep(0.0, 1.0, length(q)));

  vec4 lights = texture(u_lights, v_uv);
  vec4 near = texture(u_glow, v_uv);
  vec4 far = texture(u_wide, v_uv);
  vec3 glow = near.rgb, wide = far.rgb;
  vec4 all = lights * 1.25 + near * 0.62 + far * 0.4;
  // The formation hangs in front of the towers, everything else stays behind them.
  float front = clamp(all.a / max(dot(all.rgb, vec3(1.0 / 3.0)), 1e-3), 0.0, 1.0);
  vec3 add = shoulder(all.rgb * quiet) * mix(sky, 1.0, front);
  // A little glow spills over the towers; the sparks themselves stay behind them.
  add += shoulder(wide * 0.35 + glow * 0.08) * (1.0 - sky) * (1.0 - water) * quiet;

  // Bursts light the haze, the facades and the water, scaled by the artwork's own brightness.
  vec3 lit = vec3(0.0);
  for (int i = 0; i < 4; i++) {
    float d = distance(px, u_flash[i].xy) / u_flash[i].z;
    lit += u_flashColor[i] * u_flash[i].w / (1.0 + d * d * 2.4);
  }
  add += base * lit * (sky * 0.55 + (1.0 - sky) * 1.15) * quiet;

  // First light, slowly rising behind the horizon.
  float lift = (u_horizon - photo.y);
  float aspect = u_photoRect.z / u_photoRect.w;
  float dx = (photo.x - u_dawnX) * aspect;
  float band = exp(-max(lift, 0.0) * 13.0) * exp(-dx * dx * 0.55);
  float core = exp(-(dx * dx * 5.0 + lift * lift * 190.0));
  vec3 dawn = vec3(1.0, 0.42, 0.24) * band * 0.34 + vec3(1.0, 0.72, 0.46) * core * 0.42;
  add += dawn * u_dawn * sky;

  // A lit facade right behind the digits would swallow them.
  float shade = 0.72 * smoothstep(0.0, 0.16, near.a) * (1.0 - sky) * (1.0 - water);
  vec3 target = base * (1.0 - shade) + add;
  if (water > 0.004) {
    float depth = clamp((photo.y - u_horizon) / (1.0 - u_horizon), 0.0, 1.0);
    // Ripples are large up close and fine far away.
    float row = 1.0 / (depth * 1.1 + 0.035);
    vec2 w = vec2(photo.x * aspect * 5.0 * (0.4 + row * 0.12), row * 5.0);
    float n1 = noise(w * vec2(2.0, 3.4) + vec2(u_time * 0.10, u_time * 0.62));
    float n2 = noise(w * vec2(5.3, 7.7) - vec2(u_time * 0.16, u_time * -0.86));
    float ripple = (n1 - 0.5) * 0.65 + (n2 - 0.5) * 0.35;
    float strength = 0.25 + depth * 0.95;
    vec2 shift = vec2(ripple * 0.0045, (n2 - 0.5) * 0.009) * strength;
    vec3 surface = texture(u_photo, vec2(photo.x + shift.x, max(photo.y + shift.y, u_horizon + 0.002))).rgb;
    // Reflection: folded over the horizon, compressed and smeared vertically.
    float mirrorY = u_horizon - (photo.y - u_horizon) * 1.75;
    vec2 m = vec2(photo.x + ripple * 0.022 * strength, mirrorY + (n1 - 0.5) * 0.05 * strength);
    vec3 refl = vec3(0.0);
    for (int i = -3; i <= 3; i++) {
      vec2 at = (u_photoRect.xy + (m + vec2(0.0, float(i) * 0.016)) * u_photoRect.zw) / u_view;
      at.y = 1.0 - at.y;
      float weight = 1.0 - abs(float(i)) * 0.24;
      refl += (texture(u_glow, at).rgb * 0.95 + texture(u_wide, at).rgb * 0.5) * weight;
    }
    float glint = smoothstep(0.34, 0.78, n1 * 0.6 + n2 * 0.4);
    refl = shoulder(refl * 0.34) * (0.3 + glint * 1.25) * (1.0 - depth * 0.55);
    surface += vec3(1.0, 0.50, 0.30) * u_dawn * exp(-dx * dx * 3.2) * exp(-depth * 4.5) * (0.12 + glint * 0.42);
    target = mix(target, surface + refl * quiet + add, water);
  }
  if (dot(abs(target - base), vec3(1.0)) > 0.002) target += (hash(px + fract(u_time)) - 0.5) / 255.0;
  target = clamp(target, 0.0, 1.0);

  // The wallpaper lies under this canvas. Emit the smallest alpha that turns it into the target
  // color as regular premultiplied output (rgb <= alpha). Light with alpha 0 looks the same where
  // the compositor simply adds it, but other machines drop it and the sky stays empty.
  vec3 raise = (target - base) / max(1.0 - base, 1e-3);
  vec3 lower = (base - target) / max(base, 1e-3);
  vec3 need = max(raise, lower);
  float alpha = clamp(max(max(need.r, max(need.g, need.b)), water), 0.0, 1.0);
  outColor = vec4(clamp(target - base * (1.0 - alpha), 0.0, alpha), alpha);
}
`;
