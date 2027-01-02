// The clock in 3D, from the same STL files you print. Sizes are in millimeters,
// with the panel's lower-left corner at 0,0 and the front facing +z, as in the case design.
import * as THREE from './three.module.min.js';

const COLORS = { White: '#f4f2ec', Black: '#2b2b2d', Red: '#d8321f', Blue: '#1747e0' };
const $ = id => document.getElementById(id);

async function readStl(url) {
  const reply = await fetch(url);
  if (!reply.ok) throw new Error(url);
  const view = new DataView(await reply.arrayBuffer()), count = view.getUint32(80, true);
  const points = new Float32Array(count * 9);
  for (let i = 0; i < count; i++) for (let j = 0; j < 9; j++) points[i * 9 + j] = view.getFloat32(96 + i * 50 + j * 4, true);
  const geometry = new THREE.BufferGeometry();
  geometry.setAttribute('position', new THREE.BufferAttribute(points, 3));
  geometry.computeVertexNormals();
  return geometry;
}

// Draws the 64x32 texture as round LEDs
const ledMaterial = map => new THREE.ShaderMaterial({
  uniforms: { map: { value: map } },
  vertexShader: 'varying vec2 at; void main() { at = uv; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0); }',
  fragmentShader: `
    uniform sampler2D map; varying vec2 at;
    void main() {
      vec2 p = at * vec2(64.0, 32.0);
      float edge = fwidth(p.x) + fwidth(p.y);
      float led = 1.0 - smoothstep(0.42 - edge * 0.4, 0.42 + edge * 0.4, length(fract(p) - 0.5));
      vec3 color = texture2D(map, (floor(p) + 0.5) / vec2(64.0, 32.0)).rgb;
      gl_FragColor = vec4(mix(color * 0.16 + 0.012, max(color, vec3(0.1)), led), 1.0);
    }`,
});

function makeClock(canvas, { body, back }, map, shell, view) {
  const renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true });
  const scene = new THREE.Scene(), camera = new THREE.PerspectiveCamera(view.fov, 1, 10, 3000);
  camera.position.set(0, 0, view.far);
  scene.add(new THREE.HemisphereLight('#ffffff', '#b98d20', 2.1));
  const sun = new THREE.DirectionalLight('#ffffff', 2.4);
  sun.position.set(-160, 260, 240);
  scene.add(sun);

  const clock = new THREE.Group(), inside = new THREE.Group();  // turns about its middle
  inside.position.set(-80, -40, -27);
  clock.add(inside);
  scene.add(clock);
  const plain = color => new THREE.MeshStandardMaterial({ color, roughness: .7 });
  const box = (to, color, [x0, y0, z0], [x1, y1, z1]) => {
    const mesh = new THREE.Mesh(new THREE.BoxGeometry(x1 - x0, y1 - y0, z1 - z0), plain(color));
    mesh.position.set((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2);
    to.add(mesh);
  };
  inside.add(new THREE.Mesh(body, shell));

  const panel = new THREE.Group();
  box(panel, '#1b1b1d', [0, 0, 40.05], [160, 80, 54.2]);
  const leds = new THREE.Mesh(new THREE.PlaneGeometry(160, 80), ledMaterial(map));
  leds.position.set(80, 40, 54.3);
  panel.add(leds);
  inside.add(panel);

  const rear = new THREE.Group(), lid = new THREE.Mesh(back, shell);
  lid.position.z = -2;
  rear.add(lid);
  // The controller, in the case design's board coordinates
  const board = new THREE.Group();
  board.position.set(.2, 11.25, 16.05);
  box(board, '#17171a', [0, 0, 0], [65, 57.5, 1.6]);
  for (const t of [30.7, 42.6]) box(board, '#c9c9cc', [-1.6, t, -3.3], [6.2, t + 9.1, 0]);
  box(board, '#2c2c2f', [57, 5.2, -10], [67.7, 34, 0]);
  box(board, '#f2f2f2', [54.8, 35.9, -10], [66.5, 52.3, 0]);
  box(board, '#20222e', [16.2, 27.3, -10], [52.2, 52.6, 0]);
  box(board, '#c9c9cc', [11, 0, -3.3], [30, 26, 0]);
  const wheel = new THREE.Mesh(new THREE.CylinderGeometry(6.85, 6.85, 3.9, 40), plain('#161618'));
  wheel.rotation.x = Math.PI / 2;
  wheel.position.set(.75, 12.45, -2);
  board.add(wheel);
  rear.add(board);
  inside.add(rear);

  const state = { x: view.x, y: view.y, apart: view.apart || 0, toX: view.x, toY: view.y, visible: false };
  let drag = null;
  canvas.addEventListener('pointerdown', e => {
    drag = { x: e.clientX, y: e.clientY };
    canvas.setPointerCapture(e.pointerId);
  });
  canvas.addEventListener('pointermove', e => {
    if (!drag) return;
    state.toY += (e.clientX - drag.x) * .01;
    if (e.pointerType === 'mouse') state.toX = Math.max(-.9, Math.min(.9, state.toX + (e.clientY - drag.y) * .01));
    drag = { x: e.clientX, y: e.clientY };
  });
  for (const type of ['pointerup', 'pointercancel']) canvas.addEventListener(type, () => drag = null);
  new IntersectionObserver(entries => state.visible = entries.at(-1).isIntersecting)  // the latest, as a fast scroll reports several
    .observe(canvas);

  state.draw = () => {
    const w = Math.round(canvas.clientWidth * Math.min(devicePixelRatio, 2)), h = Math.round(w * view.shape);
    if (w && (canvas.width !== w || canvas.height !== h)) {
      renderer.setSize(w, h, false);
      camera.aspect = w / h;
      camera.updateProjectionMatrix();
    }
    state.x += (state.toX - state.x) * .14;
    state.y += (state.toY - state.y) * .14;
    clock.rotation.set(state.x, state.y, 0);
    panel.position.z = state.apart * 50;
    rear.position.z = state.apart * -75;
    renderer.render(scene, camera);
  };
  return state;
}

export async function startModels({ current, still, pick }) {
  const [body, back] = await Promise.all(['body', 'back'].map(p => readStl(`case/led-matrix-case-${p}.stl`)));
  const parts = { body, back }, shell = new THREE.MeshStandardMaterial({ color: COLORS.White, roughness: .62 });

  const data = new Uint8Array(8192);
  const makeMap = () => {
    const map = new THREE.DataTexture(data, 64, 32);
    map.flipY = true;
    map.needsUpdate = true;
    return map;
  };
  const maps = [makeMap(), makeMap()];  // one for each view
  const hero = makeClock($('clock'), parts, maps[0], shell, { fov: 24, far: 385, shape: .6, x: .2, y: .5 });
  const apart = makeClock($('parts'), parts, maps[1], shell, { fov: 24, far: 540, shape: .7, x: .34, y: -2.5, apart: 1 });
  if (!still) hero.y = -.5;  // turns into place

  for (const [name, color] of Object.entries(COLORS)) {
    const b = document.createElement('button');
    b.type = 'button';
    b.setAttribute('aria-label', name);
    b.setAttribute('aria-pressed', name === 'White');
    b.innerHTML = `<i style="--c:${color}"></i>`;
    b.onclick = () => { pick($('colors'), b); shell.color.set(color); };
    $('colors').append(b);
  }
  let behind = false;
  $('turn').onclick = () => {
    behind = !behind;
    hero.toX = .2;
    hero.toY = behind ? Math.PI - .5 : .5;
    $('turn').textContent = behind ? 'See the front' : 'See the back';
  };
  $('scenes').addEventListener('click', () => { if (behind) $('turn').click(); });
  const slide = () => apart.apart = $('apart').value / 100;
  $('apart').oninput = slide;
  slide();  // it may have been moved while this loaded

  const step = () => {
    if (hero.visible || apart.visible) {
      data.set(current());
      maps.forEach(m => m.needsUpdate = true);
    }
    for (const view of [hero, apart]) if (view.visible) view.draw();
    requestAnimationFrame(step);
  };
  step();
}
