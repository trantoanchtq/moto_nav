import Compression
import CoreBluetooth
import CoreLocation
import ExpoModulesCore
import Foundation
import MapKit
import Network

private let kServiceUuid = CBUUID(string: "6e5a0001-7b4e-4f2c-9d1e-56494c494e45")
private let kRxCharUuid  = CBUUID(string: "6e5a0002-7b4e-4f2c-9d1e-56494c494e45")
private let kTxCharUuid  = CBUUID(string: "6e5a0003-7b4e-4f2c-9d1e-56494c494e45")

private final class MnavMappedReader {
  private let mappedData: Data
  let datasetVer: UInt32
  let tileCount: Int
  private let indexOffset: Int
  private let lock = NSLock()
  private let scratch = UnsafeMutablePointer<UInt8>.allocate(capacity: 4096)

  init(path: String) throws {
    let url = URL(fileURLWithPath: path)
    let data = try Data(contentsOf: url, options: .alwaysMapped)
    guard data.count >= 24 else { throw NSError(domain: "Mnav", code: 1) }
    let magic = String(data: data.subdata(in: 0..<4), encoding: .ascii)
    let ver = data.readUInt32LE(at: 4)
    guard magic == "MNAV", ver == 2 else { throw NSError(domain: "Mnav", code: 2) }
    let rawCount = data.readUInt32LE(at: 12)
    let rawIndexOff = data.readUInt32LE(at: 16)
    guard rawIndexOff >= 24,
          Int(rawIndexOff) <= data.count,
          Int(rawCount) <= (data.count - Int(rawIndexOff)) / 16 else {
      throw NSError(domain: "Mnav", code: 3)
    }
    self.mappedData = data
    self.datasetVer = data.readUInt32LE(at: 8)
    self.tileCount = Int(rawCount)
    self.indexOffset = Int(rawIndexOff)
  }

  deinit {
    scratch.deallocate()
  }

  func getTileBase64(tx: Int32, ty: Int32) -> String? {
    lock.lock()
    defer { lock.unlock() }
    var lo = 0
    var hi = tileCount - 1
    while lo <= hi {
      let mid = (lo + hi) >> 1
      let entryOff = indexOffset + mid * 16
      guard entryOff >= 0, entryOff + 16 <= mappedData.count else { return nil }
      let etx = mappedData.readInt32LE(at: entryOff)
      let ety = mappedData.readInt32LE(at: entryOff + 4)
      if etx == tx && ety == ty {
        let off = Int(mappedData.readUInt32LE(at: entryOff + 8))
        let compLen = Int(mappedData.readUInt16LE(at: entryOff + 12))
        let rawLen = Int(mappedData.readUInt16LE(at: entryOff + 14))
        guard rawLen > 0, rawLen <= 4096, compLen > 0,
              off >= 0, off <= mappedData.count,
              compLen <= mappedData.count - off else { return nil }
        let outSize = mappedData.withUnsafeBytes { rawBuf -> Int in
          guard let base = rawBuf.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return 0 }
          return compression_decode_buffer(
            scratch, 4096,
            base.advanced(by: off), compLen,
            nil, COMPRESSION_ZLIB
          )
        }
        guard outSize == rawLen else { return nil }
        return Data(bytes: scratch, count: outSize).base64EncodedString()
      }
      if etx < tx || (etx == tx && ety < ty) {
        lo = mid + 1
      } else {
        hi = mid - 1
      }
    }
    return nil
  }
}

private extension Data {
  func readUInt16LE(at off: Int) -> UInt16 {
    return UInt16(self[off]) | (UInt16(self[off + 1]) << 8)
  }
  func readUInt32LE(at off: Int) -> UInt32 {
    return UInt32(self[off])
      | (UInt32(self[off + 1]) << 8)
      | (UInt32(self[off + 2]) << 16)
      | (UInt32(self[off + 3]) << 24)
  }
  func readInt32LE(at off: Int) -> Int32 {
    return Int32(bitPattern: readUInt32LE(at: off))
  }
}

// ExpoModulesCore.Module does not inherit from NSObject; keep Cocoa delegates here.
private final class MotoNavBridgeDelegate: NSObject, CLLocationManagerDelegate, CBCentralManagerDelegate, CBPeripheralDelegate {
  weak var owner: MotoNavNativeModule?

  func locationManager(_ manager: CLLocationManager, didUpdateLocations locations: [CLLocation]) {
    owner?.handleLocations(locations)
  }

  func locationManagerDidChangeAuthorization(_ manager: CLLocationManager) {
    owner?.handleLocationAuth(manager.authorizationStatus)
  }

  func locationManager(_ manager: CLLocationManager, didFailWithError error: Error) {
    owner?.handleLocationError(error)
  }

  func centralManager(_ central: CBCentralManager, willRestoreState dict: [String: Any]) {
    owner?.handleBleRestore(dict)
  }

  func centralManagerDidUpdateState(_ central: CBCentralManager) {
    owner?.handleBleState(central)
  }

  func centralManager(_ central: CBCentralManager, didDiscover p: CBPeripheral, advertisementData: [String: Any], rssi RSSI: NSNumber) {
    owner?.handleBleDiscover(central, peripheral: p)
  }

  func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
    owner?.handleBleConnect(peripheral)
  }

  func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
    owner?.handleBleFailToConnect(central, peripheral: peripheral, error: error)
  }

  func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
    owner?.handleBleDisconnect(central, peripheral: peripheral)
  }

  func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
    owner?.handleDiscoverServices(peripheral, error: error)
  }

  func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
    owner?.handleDiscoverChars(peripheral, service: service, error: error)
  }

  func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic, error: Error?) {
    owner?.handleNotifyState(peripheral, characteristic: characteristic, error: error)
  }

  func peripheral(_ peripheral: CBPeripheral, didModifyServices invalidatedServices: [CBService]) {
    owner?.handleModifyServices(peripheral)
  }

  func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
    owner?.handleRxValue(characteristic)
  }

  func peripheralIsReady(toSendWriteWithoutResponse peripheral: CBPeripheral) {
    owner?.handleBleReady(peripheral)
  }
}

public class MotoNavNativeModule: Module {
  private let ioQueue = DispatchQueue(label: "vn.motonav.io")
  private static let kLastBleUuidKey = "vn.motonav.lastBleUuid"

  private lazy var bridgeDelegate: MotoNavBridgeDelegate = {
    let d = MotoNavBridgeDelegate()
    d.owner = self
    return d
  }()

  private lazy var locMgr: CLLocationManager = {
    let m = CLLocationManager()
    m.delegate = self.bridgeDelegate
    m.desiredAccuracy = kCLLocationAccuracyBestForNavigation
    m.distanceFilter = kCLDistanceFilterNone
    m.pausesLocationUpdatesAutomatically = false
    m.showsBackgroundLocationIndicator = true
    return m
  }()
  private var bgSession: Any? = nil

  private var central: CBCentralManager?
  private var targetPeripheral: CBPeripheral?
  private var rxChar: CBCharacteristic?
  private var txChar: CBCharacteristic?
  private var bleAutoReconnect = false
  private var bleSessionReady = false
  private var targetBleId: UUID? = nil

  private var tcpConn: NWConnection?
  private var tcpReady = false
  private var mnavReader: MnavMappedReader?
  private var activeSearch: MKLocalSearch?
  private let geocoder = CLGeocoder()

  public func definition() -> ModuleDefinition {
    Name("MotoNavNative")

    Events("onLocationFix", "onLocationAuth", "onBleState", "onBleRxBytes", "onBleReady", "onTcpState", "onTcpRxBytes")

    Function("startLocation") { (activityMode: String) in
      DispatchQueue.main.async {
        if self.locMgr.authorizationStatus == .notDetermined {
          self.locMgr.requestWhenInUseAuthorization()
        }
        self.locMgr.requestAlwaysAuthorization()
        self.locMgr.activityType = (activityMode == "automotiveNavigation") ? .automotiveNavigation : .otherNavigation
        self.locMgr.allowsBackgroundLocationUpdates = true
        self.locMgr.pausesLocationUpdatesAutomatically = false
        if #available(iOS 17.0, *), self.bgSession == nil {
          self.bgSession = CLBackgroundActivitySession()
        }
        self.locMgr.startUpdatingLocation()
      }
    }

    Function("setActivityMode") { (activityMode: String) in
      DispatchQueue.main.async {
        self.locMgr.activityType = (activityMode == "automotiveNavigation") ? .automotiveNavigation : .otherNavigation
      }
    }

    Function("setLocationStandby") { (on: Bool) in
      DispatchQueue.main.async {
        self.locMgr.desiredAccuracy = on ? kCLLocationAccuracyThreeKilometers : kCLLocationAccuracyBestForNavigation
      }
    }

    Function("stopLocation") {
      DispatchQueue.main.async {
        self.locMgr.stopUpdatingLocation()
        if #available(iOS 17.0, *), let sess = self.bgSession as? CLBackgroundActivitySession {
          sess.invalidate()
          self.bgSession = nil
        }
      }
    }

    Function("connectBle") { (peripheralUuid: String?) in
      self.ioQueue.async {
        self.bleAutoReconnect = true
        self.bleSessionReady = false
        let storedId = UserDefaults.standard.string(forKey: MotoNavNativeModule.kLastBleUuidKey)
        self.targetBleId = (peripheralUuid ?? storedId).flatMap { UUID(uuidString: $0) }
        if self.central == nil {
          self.central = CBCentralManager(
            delegate: self.bridgeDelegate,
            queue: self.ioQueue,
            options: [CBCentralManagerOptionRestoreIdentifierKey: "vn.motonav.ble.central"]
          )
        } else {
          self.startOrResumeBle()
        }
      }
    }

    Function("disconnectBle") {
      self.ioQueue.async {
        self.bleAutoReconnect = false
        self.bleSessionReady = false
        self.central?.stopScan()
        if let p = self.targetPeripheral {
          self.central?.cancelPeripheralConnection(p)
        }
        self.rxChar = nil
        self.txChar = nil
        self.sendEvent("onBleState", ["state": "disconnected"])
      }
    }

    Function("forgetBle") {
      self.ioQueue.async {
        self.bleAutoReconnect = false
        self.bleSessionReady = false
        self.central?.stopScan()
        if let p = self.targetPeripheral {
          self.central?.cancelPeripheralConnection(p)
        }
        self.targetPeripheral = nil
        self.targetBleId = nil
        self.rxChar = nil
        self.txChar = nil
        UserDefaults.standard.removeObject(forKey: MotoNavNativeModule.kLastBleUuidKey)
        self.sendEvent("onBleState", ["state": "disconnected"])
      }
    }

    Function("bleMaxWriteLen") { () -> Int in
      return self.ioQueue.sync {
        guard let p = self.targetPeripheral else { return 20 }
        return max(20, p.maximumWriteValueLength(for: .withoutResponse))
      }
    }

    Function("bleCanWrite") { () -> Bool in
      return self.ioQueue.sync {
        guard self.bleSessionReady, let p = self.targetPeripheral, self.rxChar != nil else { return false }
        return p.state == .connected && p.canSendWriteWithoutResponse
      }
    }

    Function("bleWriteBase64") { (b64: String) -> Bool in
      guard let data = Data(base64Encoded: b64) else { return false }
      return self.ioQueue.sync {
        guard self.bleSessionReady,
              let p = self.targetPeripheral,
              let rx = self.rxChar,
              p.state == .connected,
              p.canSendWriteWithoutResponse else {
          return false
        }
        p.writeValue(data, for: rx, type: .withoutResponse)
        return true
      }
    }

    Function("connectTcp") { (host: String, port: Int) in
      self.ioQueue.async {
        self.tcpReady = false
        self.tcpConn?.cancel()
        self.tcpConn = nil
        let rawPort = UInt16(max(1, min(65535, port)))
        guard let nwPort = NWEndpoint.Port(rawValue: rawPort) else { return }
        let conn = NWConnection(host: NWEndpoint.Host(host), port: nwPort, using: .tcp)
        conn.stateUpdateHandler = { [weak self, weak conn] st in
          guard let self = self, let conn = conn, self.tcpConn === conn else { return }
          switch st {
          case .ready:
            self.tcpReady = true
          case .failed, .cancelled:
            self.tcpReady = false
          default:
            self.tcpReady = false
          }
          self.sendEvent("onTcpState", ["state": "\(st)"])
        }
        self.tcpConn = conn
        self.receiveTcpLoop(conn)
        conn.start(queue: self.ioQueue)
      }
    }

    Function("disconnectTcp") {
      self.ioQueue.async {
        self.tcpReady = false
        self.tcpConn?.cancel()
        self.tcpConn = nil
        self.sendEvent("onTcpState", ["state": "disconnected"])
      }
    }

    Function("tcpWriteBase64") { (b64: String) -> Bool in
      guard let data = Data(base64Encoded: b64) else { return false }
      return self.ioQueue.sync {
        guard let conn = self.tcpConn, self.tcpReady else { return false }
        conn.send(content: data, completion: .contentProcessed { [weak self, weak conn] err in
          guard let self = self, let conn = conn, self.tcpConn === conn else { return }
          if err != nil {
            self.tcpReady = false
            conn.cancel()
            self.tcpConn = nil
            self.sendEvent("onTcpState", ["state": "disconnected"])
          }
        })
        return true
      }
    }

    Function("openBundledMap") { () -> [String: Any] in
      let bundles = [Bundle.main, Bundle(for: MotoNavNativeModule.self)]
      var mapUrl: URL? = nil
      for b in bundles {
        if let u = b.url(forResource: "hanoi", withExtension: "mnav") {
          mapUrl = u
          break
        }
      }
      guard let mUrl = mapUrl else {
        return ["ok": false, "tileCount": 0, "datasetVer": 0]
      }
      do {
        let reader = try MnavMappedReader(path: mUrl.path)
        self.mnavReader = reader
        var signsB64: String? = nil
        for b in bundles {
          if let sUrl = b.url(forResource: "hanoi_signs", withExtension: "bin"),
             let sData = try? Data(contentsOf: sUrl) {
            signsB64 = sData.base64EncodedString()
            break
          }
        }
        return [
          "ok": true,
          "tileCount": reader.tileCount,
          "datasetVer": Int(reader.datasetVer),
          "signsB64": signsB64 as Any,
        ]
      } catch {
        self.mnavReader = nil
        return ["ok": false, "tileCount": 0, "datasetVer": 0]
      }
    }

    Function("getMnavTileBase64") { (tx: Int, ty: Int) -> String? in
      return self.mnavReader?.getTileBase64(tx: Int32(tx), ty: Int32(ty))
    }

    AsyncFunction("searchPlaces") { (query: String, lat: Double, lon: Double, promise: Promise) in
      let trimmed = query.trimmingCharacters(in: .whitespacesAndNewlines)
      if trimmed.isEmpty {
        promise.resolve([])
        return
      }
      DispatchQueue.main.async {
        self.activeSearch?.cancel()
        let req = MKLocalSearch.Request()
        req.naturalLanguageQuery = trimmed
        let centerLat = (abs(lat) <= 85.0 && abs(lon) <= 180.0 && (lat != 0.0 || lon != 0.0)) ? lat : 21.0285
        let centerLon = (abs(lat) <= 85.0 && abs(lon) <= 180.0 && (lat != 0.0 || lon != 0.0)) ? lon : 105.8542
        req.region = MKCoordinateRegion(
          center: CLLocationCoordinate2D(latitude: centerLat, longitude: centerLon),
          latitudinalMeters: 25000,
          longitudinalMeters: 25000
        )
        let search = MKLocalSearch(request: req)
        self.activeSearch = search
        search.start { [weak self] resp, _ in
          if self?.activeSearch === search { self?.activeSearch = nil }
          guard let items = resp?.mapItems else {
            promise.resolve([])
            return
          }
          var out: [[String: Any]] = []
          for item in items.prefix(8) {
            let pm = item.placemark
            let coord = pm.coordinate
            let title = item.name ?? pm.name ?? trimmed
            var parts: [String] = []
            if let st = pm.thoroughfare, !st.isEmpty {
              if let sub = pm.subThoroughfare, !sub.isEmpty {
                parts.append("\(sub) \(st)")
              } else {
                parts.append(st)
              }
            }
            if let district = pm.subLocality, !district.isEmpty { parts.append(district) }
            if let city = pm.locality, !city.isEmpty { parts.append(city) }
            out.append([
              "title": title,
              "subtitle": parts.joined(separator: ", "),
              "lat": coord.latitude,
              "lon": coord.longitude,
              "source": "apple",
            ])
          }
          promise.resolve(out)
        }
      }
    }

    AsyncFunction("reverseGeocode") { (lat: Double, lon: Double, promise: Promise) in
      DispatchQueue.main.async {
        self.geocoder.cancelGeocode()
        let loc = CLLocation(latitude: lat, longitude: lon)
        self.geocoder.reverseGeocodeLocation(loc) { placemarks, _ in
          guard let pm = placemarks?.first else {
            promise.resolve("")
            return
          }
          var parts: [String] = []
          func appendUnique(_ raw: String?) {
            guard let s = raw?.trimmingCharacters(in: .whitespacesAndNewlines), !s.isEmpty else { return }
            if !parts.contains(s) { parts.append(s) }
          }
          if let st = pm.thoroughfare, !st.isEmpty {
            if let sub = pm.subThoroughfare, !sub.isEmpty {
              appendUnique("\(sub) \(st)")
            } else {
              appendUnique(st)
            }
          } else {
            appendUnique(pm.name)
          }
          appendUnique(pm.subLocality)
          appendUnique(pm.locality)
          promise.resolve(parts.joined(separator: ", "))
        }
      }
    }

    View(MotoNavMapView.self) {
      Events("onMapTap")

      Prop("centerLat") { (view: MotoNavMapView, value: Double) in
        view.setCenterLat(value)
      }
      Prop("centerLon") { (view: MotoNavMapView, value: Double) in
        view.setCenterLon(value)
      }
      Prop("focusSeq") { (view: MotoNavMapView, value: Int) in
        view.setFocusSeq(value)
      }
      Prop("pinLat") { (view: MotoNavMapView, value: Double) in
        view.setPinLat(value)
      }
      Prop("pinLon") { (view: MotoNavMapView, value: Double) in
        view.setPinLon(value)
      }
      Prop("pinTitle") { (view: MotoNavMapView, value: String) in
        view.setPinTitle(value)
      }
      Prop("routeCoordsJson") { (view: MotoNavMapView, value: String) in
        view.setRouteCoordsJson(value)
      }
      Prop("alertsJson") { (view: MotoNavMapView, value: String) in
        view.setAlertsJson(value)
      }
      Prop("showsUserLocation") { (view: MotoNavMapView, value: Bool) in
        view.setShowsUserLocation(value)
      }

      OnViewDidUpdateProps { (view: MotoNavMapView) in
        view.applyPendingUpdates()
      }
    }
  }

  private func receiveTcpLoop(_ conn: NWConnection) {
    conn.receive(minimumIncompleteLength: 1, maximumLength: 4096) { [weak self, weak conn] data, _, isDone, err in
      guard let self = self, let conn = conn, self.tcpConn === conn else { return }
      if let d = data, !d.isEmpty {
        self.sendEvent("onTcpRxBytes", ["b64": d.base64EncodedString()])
      }
      if err == nil && !isDone {
        self.receiveTcpLoop(conn)
      } else {
        self.tcpReady = false
        self.tcpConn = nil
        self.sendEvent("onTcpState", ["state": "disconnected"])
      }
    }
  }

  private func startOrResumeBle() {
    guard let c = central, c.state == .poweredOn else { return }
    if let p = targetPeripheral {
      p.delegate = bridgeDelegate
      c.connect(p, options: nil)
      return
    }
    if let uid = targetBleId, let known = c.retrievePeripherals(withIdentifiers: [uid]).first {
      targetPeripheral = known
      known.delegate = bridgeDelegate
      c.connect(known, options: nil)
      return
    }
    let connected = c.retrieveConnectedPeripherals(withServices: [kServiceUuid])
    if let existing = connected.first {
      targetPeripheral = existing
      existing.delegate = bridgeDelegate
      c.connect(existing, options: nil)
      return
    }
    c.scanForPeripherals(withServices: [kServiceUuid], options: nil)
  }

  fileprivate func handleLocations(_ locations: [CLLocation]) {
    guard let loc = locations.last,
          abs(loc.timestamp.timeIntervalSinceNow) <= 15.0 else { return }
    sendEvent("onLocationFix", [
      "tMs": Int(loc.timestamp.timeIntervalSince1970 * 1000.0),
      "lat": loc.coordinate.latitude,
      "lon": loc.coordinate.longitude,
      "speedMps": max(0.0, loc.speed),
      "courseDeg": loc.course,
      "courseAccDeg": loc.courseAccuracy >= 0 ? loc.courseAccuracy : 99.0,
      "hAccM": loc.horizontalAccuracy >= 0 ? loc.horizontalAccuracy : 99.0,
      "gpsOk": loc.horizontalAccuracy >= 0 && loc.horizontalAccuracy <= 65.0
    ])
  }

  fileprivate func handleLocationAuth(_ status: CLAuthorizationStatus) {
    sendEvent("onLocationAuth", ["status": Int(status.rawValue)])
  }

  fileprivate func handleLocationError(_ error: Error) {
    sendEvent("onLocationAuth", ["error": error.localizedDescription])
  }

  fileprivate func handleBleRestore(_ dict: [String: Any]) {
    if let restored = dict[CBCentralManagerRestoredStatePeripheralsKey] as? [CBPeripheral], let p = restored.first {
      targetPeripheral = p
      p.delegate = bridgeDelegate
      bleAutoReconnect = true
    }
  }

  fileprivate func handleBleState(_ c: CBCentralManager) {
    sendEvent("onBleState", ["state": "\(c.state.rawValue)"])
    if c.state != .poweredOn {
      rxChar = nil
      txChar = nil
      bleSessionReady = false
    } else if bleAutoReconnect {
      startOrResumeBle()
    }
  }

  fileprivate func handleBleDiscover(_ c: CBCentralManager, peripheral p: CBPeripheral) {
    c.stopScan()
    targetPeripheral = p
    p.delegate = bridgeDelegate
    c.connect(p, options: nil)
  }

  fileprivate func handleBleConnect(_ peripheral: CBPeripheral) {
    UserDefaults.standard.set(peripheral.identifier.uuidString, forKey: MotoNavNativeModule.kLastBleUuidKey)
    peripheral.delegate = bridgeDelegate
    bleSessionReady = false
    rxChar = nil
    txChar = nil
    sendEvent("onBleState", ["state": "discovering", "id": peripheral.identifier.uuidString])
    peripheral.discoverServices([kServiceUuid])
  }

  fileprivate func handleBleFailToConnect(_ c: CBCentralManager, peripheral: CBPeripheral, error: Error?) {
    guard peripheral.identifier == targetPeripheral?.identifier else { return }
    rxChar = nil
    txChar = nil
    bleSessionReady = false
    sendEvent("onBleState", ["state": "reconnecting", "error": error?.localizedDescription ?? ""])
    if bleAutoReconnect {
      ioQueue.asyncAfter(deadline: .now() + 1.5) { [weak self] in
        self?.startOrResumeBle()
      }
    }
  }

  fileprivate func handleBleDisconnect(_ c: CBCentralManager, peripheral: CBPeripheral) {
    guard peripheral.identifier == targetPeripheral?.identifier else { return }
    rxChar = nil
    txChar = nil
    bleSessionReady = false
    if bleAutoReconnect {
      sendEvent("onBleState", ["state": "reconnecting"])
      c.connect(peripheral, options: nil)
    } else {
      sendEvent("onBleState", ["state": "disconnected"])
    }
  }

  fileprivate func handleDiscoverServices(_ peripheral: CBPeripheral, error: Error?) {
    guard peripheral.identifier == targetPeripheral?.identifier else { return }
    if let error = error {
      sendEvent("onBleState", ["state": "reconnecting", "error": error.localizedDescription])
      if bleAutoReconnect {
        ioQueue.asyncAfter(deadline: .now() + 1.0) { [weak self, weak peripheral] in
          guard let self = self, let p = peripheral, self.targetPeripheral?.identifier == p.identifier, p.state == .connected else { return }
          p.discoverServices([kServiceUuid])
        }
      }
      return
    }
    guard let svc = peripheral.services?.first(where: { $0.uuid == kServiceUuid }) else {
      sendEvent("onBleState", ["state": "reconnecting", "error": "Service not found"])
      if bleAutoReconnect {
        ioQueue.asyncAfter(deadline: .now() + 1.0) { [weak self, weak peripheral] in
          guard let self = self, let p = peripheral, self.targetPeripheral?.identifier == p.identifier, p.state == .connected else { return }
          p.discoverServices([kServiceUuid])
        }
      }
      return
    }
    peripheral.discoverCharacteristics([kRxCharUuid, kTxCharUuid], for: svc)
  }

  fileprivate func handleDiscoverChars(_ peripheral: CBPeripheral, service: CBService, error: Error?) {
    guard peripheral.identifier == targetPeripheral?.identifier else { return }
    if let error = error {
      sendEvent("onBleState", ["state": "reconnecting", "error": error.localizedDescription])
      return
    }
    for ch in service.characteristics ?? [] {
      if ch.uuid == kRxCharUuid { rxChar = ch }
      if ch.uuid == kTxCharUuid { txChar = ch }
    }
    guard rxChar != nil, let tx = txChar else {
      sendEvent("onBleState", ["state": "reconnecting", "error": "Characteristics missing"])
      return
    }
    if tx.isNotifying {
      bleSessionReady = true
      sendEvent("onBleState", ["state": "connected", "id": peripheral.identifier.uuidString])
      sendEvent("onBleReady", ["maxWriteLen": max(20, peripheral.maximumWriteValueLength(for: .withoutResponse))])
    } else {
      peripheral.setNotifyValue(true, for: tx)
    }
  }

  fileprivate func handleNotifyState(_ peripheral: CBPeripheral, characteristic: CBCharacteristic, error: Error?) {
    guard peripheral.identifier == targetPeripheral?.identifier else { return }
    if let error = error {
      bleSessionReady = false
      sendEvent("onBleState", ["state": "reconnecting", "error": error.localizedDescription])
      return
    }
    guard characteristic.uuid == kTxCharUuid,
          characteristic.isNotifying,
          rxChar != nil,
          txChar != nil else {
      return
    }
    bleSessionReady = true
    sendEvent("onBleState", ["state": "connected", "id": peripheral.identifier.uuidString])
    sendEvent("onBleReady", ["maxWriteLen": max(20, peripheral.maximumWriteValueLength(for: .withoutResponse))])
  }

  fileprivate func handleModifyServices(_ peripheral: CBPeripheral) {
    rxChar = nil
    txChar = nil
    bleSessionReady = false
    peripheral.discoverServices([kServiceUuid])
  }

  fileprivate func handleRxValue(_ characteristic: CBCharacteristic) {
    if let d = characteristic.value, !d.isEmpty {
      sendEvent("onBleRxBytes", ["b64": d.base64EncodedString()])
    }
  }

  fileprivate func handleBleReady(_ peripheral: CBPeripheral) {
    if bleSessionReady {
      sendEvent("onBleReady", ["maxWriteLen": max(20, peripheral.maximumWriteValueLength(for: .withoutResponse))])
    }
  }
}
