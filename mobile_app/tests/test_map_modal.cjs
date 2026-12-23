// Drives the real MapModal.tsx with stubbed React/React Native: slow answers must never move the rider's pin or route.
const fs = require('fs');
const path = require('path');
const Module = require('module');
const ts = require('typescript');

let state = [];
let slot = 0;
let effects = [];
const sameDeps = (a, b) => a && b && a.length === b.length && a.every((x, k) => Object.is(x, b[k]));
const React = {
  useState(init) {
    const k = slot++;
    if (!(k in state)) state[k] = typeof init === 'function' ? init() : init;
    return [state[k], (next) => { state[k] = typeof next === 'function' ? next(state[k]) : next; }];
  },
  useRef(init) {
    const k = slot++;
    return state[k] ?? (state[k] = { current: init });
  },
  useMemo(make, deps) {
    const k = slot++;
    if (!state[k] || !sameDeps(state[k].deps, deps)) state[k] = { deps, value: make() };
    return state[k].value;
  },
  useEffect(run, deps) {
    const k = slot++;
    if (!state[k] || !sameDeps(state[k].deps, deps)) {
      state[k] = { deps };
      effects.push(run);
    }
  },
};
const el = (type, props) => ({ type, props });
const names = (...list) => Object.fromEntries(list.map((n) => [n, n]));
const stubs = {
  react: { ...React, default: React, __esModule: true },
  'react/jsx-runtime': { jsx: el, jsxs: el, Fragment: 'Fragment' },
  'react-native': {
    ...names('ActivityIndicator', 'Modal', 'Pressable', 'SafeAreaView', 'ScrollView', 'TextInput', 'View'),
    Keyboard: { dismiss() {} },
    StyleSheet: { create: (x) => x, absoluteFill: {}, hairlineWidth: 1 },
  },
  './ui': { ...names('Button', 'Icon', 'IconButton', 'Txt'), s: {}, useColors: () => ({}) },
};
const load = Module._load;
Module._load = function (request, parent, isMain) {
  if (stubs[request]) return stubs[request];
  const mod = load.call(this, request, parent, isMain);
  return request.includes('native_bridge') ? { ...mod, loadNativeMapView: () => 'MapView' } : mod;
};
for (const ext of ['.ts', '.tsx']) {
  Module._extensions[ext] = (mod, file) =>
    mod._compile(
      ts.transpileModule(fs.readFileSync(file, 'utf8'), {
        compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022, jsx: ts.JsxEmit.ReactJSX, esModuleInterop: true },
      }).outputText,
      file,
    );
}
const SRC = path.resolve(__dirname, '..', 'src');
const { MapModal } = require(path.join(SRC, 'MapModal.tsx'));
const { latLonToUnits } = require(path.join(SRC, 'protocol_v2.ts'));

const flatten = (node, out = []) => {
  if (Array.isArray(node)) node.forEach((n) => flatten(n, out));
  else if (node && node.type) {
    out.push(node);
    flatten(node.props.children, out);
  }
  return out;
};
function open(overrides) {
  state = [];
  const props = {
    visible: true, inForeground: true, mode: 'pick', initialPin: null, userLocation: null, activeRoute: null,
    provider: 'goong', goongKey: '', hasRoutingKey: true, native: null, alerts: [], savedPlaces: [],
    locate: () => new Promise(() => {}), onToggleSave() {}, onPickOnly() {}, onPickAndStart() {}, onClose() {},
    ...overrides,
  };
  const render = () => {
    let tree;
    for (let n = 0; n < 4; n++) {
      slot = 0;
      effects = [];
      tree = MapModal(props);
      effects.forEach((run) => run());
    }
    return flatten(tree);
  };
  render();
  const press = (label) => render().find((n) => n.props.label === label).props.onPress();
  return {
    press,
    map: () => render().find((n) => n.type === 'MapView').props,
    tap: (lat, lon) => render().find((n) => n.type === 'MapView').props.onMapTap({ nativeEvent: { lat, lon } }),
    search: (q) => {
      render().find((n) => n.type === 'TextInput').props.onChangeText(q);
      press('Tìm địa điểm');
    },
    results: () => render().filter((n) => n.type === 'Pressable'),
    buttons: () => render().filter((n) => n.type === 'Button').map((n) => n.props.label),
    text: () => render().filter((n) => n.type === 'Txt').map((n) => [].concat(n.props.children).join('')).join(' | '),
  };
}
const tick = () => new Promise((r) => setTimeout(r, 5));
const route = (name) => ({
  name, provider: 'goong', coords: [[21, 105], [21.1, 105.1]], steps: [], distanceM: 1000, durationS: 100, alleySteps: 0, roundaboutSteps: 0,
});

let failed = 0;
const check = (ok, msg) => {
  console.log(`${ok ? '[PASS]' : '[FAIL]'} ${msg}`);
  if (!ok) failed += 1;
};

(async () => {
  {
    let answer;
    let started;
    const m = open({
      onPreviewRoute: () => new Promise((r) => { answer = () => r(route('A')); }),
      onPickAndStart: (pin, norm) => { started = { pin, norm }; },
    });
    m.tap(21.01, 105.81);
    m.press('Xem tuyến');
    m.tap(21.09, 105.89);
    answer();
    await tick();
    m.press('Bắt đầu dẫn');
    check(started.pin.lat === 21.09 && started.norm === undefined, 'A route computed for the old pin is never used for the new one');
  }
  {
    let answer;
    const m = open({ native: {
      reverseGeocode: () => new Promise((r) => { answer = r; }),
      searchPlaces: async () => [{ title: 'Hồ Tây', subtitle: '', lat: 21.05, lon: 105.82 }],
    } });
    m.tap(21.2, 105.5);
    await tick();
    m.search('ho tay');
    await tick();
    m.results()[0].props.onPress();
    await tick();
    answer('Địa chỉ cũ');
    await tick();
    check(m.map().pinLat === 21.05 && m.map().pinTitle === 'Hồ Tây', 'A late address never moves the pin back');
  }
  {
    let answer;
    const m = open({ native: { reverseGeocode: () => new Promise((r) => { answer = r; }) }, onPreviewRoute: async () => route('A') });
    m.tap(21.2, 105.5);
    await tick();
    m.press('Xem tuyến');
    await tick();
    answer('12 Láng Hạ');
    await tick();
    check(m.map().pinTitle === '12 Láng Hạ' && m.map().routeCoordsJson !== '', 'The address of the current pin still arrives, and keeps the previewed route');
  }
  {
    const answers = [];
    const m = open({ native: { searchPlaces: () => new Promise((r) => answers.push(r)) } });
    m.search('cafe');
    m.search('cafe lang');
    answers[0]([]);
    await tick();
    answers[1]([{ title: 'Cafe Láng', subtitle: '', lat: 21, lon: 105.8 }]);
    await tick();
    check(m.results().length === 1 && !m.text().includes('Không tìm thấy'), 'A cancelled search leaves no error under the new results');
  }
  {
    const m = open({ locate: async () => ({ lat: 20.99, lon: 105.79 }) });
    await tick();
    check(m.map().centerLat === 20.99, 'The map opens at the rider even when no display is connected');
    const lost = open({ locate: async () => { throw new Error('NO_GPS'); } });
    lost.press('Vị trí của tôi');
    await tick();
    check(lost.text().includes('Chưa bắt được GPS'), 'My location says so when there is no GPS');
  }
  {
    const cam = (lat, lon) => {
      const [x, y] = latLonToUnits(lat, lon);
      return { x, y, signType: 2, value: 50, headingDeg: 65535 };
    };
    const ride = { mode: 'ride', userLocation: [21.0, 105.8], initialPin: { lat: 21.08, lon: 105.88, title: 'Đích' }, activeRoute: route('A'),
      alerts: [cam(21.001, 105.801), cam(21.081, 105.881)] };
    const shown = JSON.parse(open(ride).map().alertsJson);
    check(shown.length === 1 && Math.abs(shown[0].lat - 21.001) < 1e-4, 'While riding, the map shows cameras around the rider');
    check(open({ ...ride, activeRoute: { ...route('A'), coords: [] } }).map().routeCoordsJson === '', 'A Google route is not drawn on the Apple map');
  }
  {
    const pin = { lat: 21, lon: 105.8, title: 'X' };
    check(open({ hasRoutingKey: false, initialPin: pin }).buttons().join() === 'Chọn điểm này', 'Without an API key there is one clear button');
    check(!open({ provider: 'google', initialPin: pin }).buttons().includes('Xem tuyến'), 'No route preview with Google');
    check(open({ provider: 'valhalla', initialPin: pin }).buttons().includes('Xem tuyến'), 'Route preview works with Valhalla OSM');
    const m = open({ initialPin: pin, onPreviewRoute: async () => { throw new Error('Goong Direction HTTP 403'); } });
    m.press('Xem tuyến');
    await tick();
    check(m.text().includes('API key bị từ chối'), 'Routing errors are explained in Vietnamese');
  }
  if (failed) {
    console.error(`${failed} MAP SCREEN CHECKS FAILED`);
    process.exit(1);
  }
  console.log('ALL MAP SCREEN CHECKS PASSED');
})();
