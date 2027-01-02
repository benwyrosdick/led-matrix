import { FPS, font, scenes } from './scenes.js';

const $ = id => document.getElementById(id);
const still = matchMedia('(prefers-reduced-motion: reduce)').matches;

// The recordings: 64x32 pixel frames from the clock's own code, one above the other
const load = async png => {
  const image = new Image();
  image.src = png;
  await image.decode();
  const canvas = new OffscreenCanvas(64, image.height);
  const ctx = canvas.getContext('2d');
  ctx.drawImage(image, 0, 0);
  return ctx.getImageData(0, 0, 64, image.height).data;
};
const pixels = {};
await Promise.all(Object.keys(scenes).map(async name => pixels[name] = await load(scenes[name].png)));
const frame = (name, n) => pixels[name].subarray(n * 8192, (n + 1) * 8192);
const dark = new Uint8ClampedArray(8192);

// The clock's own layout (drawClock in src/face.h), with the visitor's time and sample weather
function clockFrame() {
  const now = new Date(), hour = String((now.getHours() + 11) % 12 + 1), minute = String(now.getMinutes()).padStart(2, '0');
  const out = frame('clock', Math.floor(now / 5000) % 4).slice();
  const box = (x, y, w, h, [r, g, b]) => {
    for (let j = y; j < y + h; j++) for (let i = x; i < x + w; i++) out.set([r, g, b, 255], (j * 64 + i) * 4);
  };
  const print = (text, x, y, size, color) => {
    for (const letter of text) {
      (font[letter] || []).forEach((bits, i) => {
        for (let j = 0; j < 8; j++) if (bits >> j & 1) box(x + i * size, y + j * size, size, size, color);
      });
      x += 6 * size;
    }
  };
  box(0, 0, 64, 17, [0, 0, 0]);
  box(16, 17, 48, 8, [0, 0, 0]);
  const white = [255, 255, 255], wide = hour.length * 12, x = Math.floor((64 - wide - 39) / 2);
  print(hour, x, 1, 2, white);
  if (now.getSeconds() % 2 === 0) for (const y of [4, 10]) box(x + wide, y, 2, 2, white);
  print(minute, x + wide + 4, 1, 2, white);
  print(now.getHours() < 12 ? 'AM' : 'PM', x + wide + 28, 1, 1, [130, 130, 150]);
  const date = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'][now.getDay()] + ' ' + now.getDate();
  print(date, 16 + Math.floor((49 - date.length * 6) / 2), 17, 1, [0, 160, 255]);
  return out;
}

// The flat panels: each pixel drawn as a round LED
function drawPanel(canvas, data) {
  const ctx = canvas.getContext('2d'), size = 12;
  if (canvas.width !== 64 * size) [canvas.width, canvas.height] = [64 * size, 32 * size];
  ctx.fillStyle = '#000';
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  for (let i = 0; i < 2048; i++) {
    const [r, g, b] = data.subarray(i * 4, i * 4 + 3);
    ctx.fillStyle = r + g + b ? `rgb(${r} ${g} ${b})` : '#1a1a1c';
    ctx.beginPath();
    ctx.arc((i % 64 + .5) * size, (Math.floor(i / 64) + .5) * size, size * .42, 0, 7);
    ctx.fill();
  }
}
for (const c of document.querySelectorAll('[data-panel]')) drawPanel(c, frame(c.dataset.panel, +(c.dataset.frame || 0)));

const pick = (group, button) => group.querySelectorAll('button').forEach(b => b.setAttribute('aria-pressed', b === button));

for (const b of $('moves').children) b.onclick = () => {
  pick($('moves'), b);
  const move = b.dataset.move;
  drawPanel($('wheelPanel'), move === 'off' ? dark : frame(move, 0));
  $('wheelPanel').setAttribute('aria-label', 'The panel showing ' + { brightness: 'the brightness', press: 'the clock', off: 'nothing', menu: 'the menu' }[move]);
};

// Scoring animations with their sounds, one at a time
let sound, stop = () => {};
for (const b of document.querySelectorAll('[data-play]')) b.onclick = () => {
  stop();
  const name = b.dataset.play, canvas = b.querySelector('canvas'), started = performance.now();
  sound = new Audio(`sounds/${name}.mp3`);
  sound.play().catch(() => {});
  let id;
  const rest = () => drawPanel(canvas, frame(name, +canvas.dataset.frame));
  stop = () => { cancelAnimationFrame(id); sound.pause(); rest(); stop = () => {}; };
  const step = () => {
    const n = Math.floor((performance.now() - started) / 1000 * FPS);
    if (n >= scenes[name].frames) return rest();
    drawPanel(canvas, frame(name, n));
    id = requestAnimationFrame(step);
  };
  if (!still) step();
};

// What the 3D clock shows
let scene = 'clock', sceneAt = 0;
function current() {
  if (scene === 'clock') return clockFrame();
  const n = Math.floor((performance.now() - sceneAt) / 1000 * FPS), { frames } = scenes[scene];
  if (frames === 1) return frame(scene, 0);
  if (still) return frame(scene, frames - 8);
  return n < frames ? frame(scene, n) : frame(scene === 'threepointer' ? 'basketball' : 'football', 0);
}
for (const b of $('scenes').children) b.onclick = () => {
  pick($('scenes'), b);
  scene = b.dataset.scene;
  sceneAt = performance.now();
};

try {
  const { startModels } = await import('./model.js');
  await startModels({ current, still, pick });
} catch (e) {  // without 3D graphics, show the panel by itself
  console.warn(e);
  for (const id of ['colors', 'turn']) $(id).hidden = true;
  const flat = document.createElement('canvas');
  flat.dataset.panel = '';
  $('clock').replaceWith(flat);
  $('parts').parentElement.hidden = true;
  setInterval(() => drawPanel(flat, current()), 1000 / FPS);
}
