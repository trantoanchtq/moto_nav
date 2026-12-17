import Compression
import CoreBluetooth
import CoreLocation
import ExpoModulesCore
import Foundation
import Network

private let kServiceUuid = CBUUID(string: "6e5a0001-7b4e-4f2c-9d1e-56494c494e45")
private let kRxCharUuid  = CBUUID(string: "6e5a0002-7b4e-4f2c-9d1e-56494c494e45")
private let kTxCharUuid  = CBUUID(string: "6e5a0003-7b4e-4f2c-9d1e-56494c494e45")

private final class MnavMappedReader {
  private let mappedData: Data
  private let tileCount: Int
  private let indexOffset: Int
  private let scratch = UnsafeMutablePointer<UInt8>.allocate(capacity: 4096)

  init(path: String) throws {
    let url = URL(fileURLWithPath: path)
    let data = try Data(contentsOf: url, options: .alwaysMapped)
    guard data.count >= 24 else { throw NSError(domain: "Mnav", code: 1) }
    let magic = String(data: data.subdata(in: 0..<4), encoding: .ascii)
    let ver = data.readUInt32LE(at: 4)
    guard magic == "MNAV", ver == 2 else { throw NSError(domain: "Mnav", code: 2) }
    self.mappedData = data
    self.tileCount = Int(data.readUInt32LE(at: 12))
    self.indexOffset = Int(data.readUInt32LE(at: 16))
  }

  deinit {
    scratch.deallocate()
  }

  func getTileBase64(tx: Int32, ty: Int32) -> String? {
    var lo = 0
    var hi = tileCount - 1
    while lo <= hi {
      let mid = (lo + hi) >> 1
      let entryOff = indexOffset + mid * 16
      let etx = mappedData.readInt32LE(at: entryOff)
      let ety = mappedData.readInt32LE(at: entryOff + 4)
      if etx == tx && ety == ty {
        let off = Int(mappedData.readUInt32LE(at: entryOff + 8))
        let compLen = Int(mappedData.readUInt16LE(at: entryOff + 12))
        let rawLen = Int(mappedData.readUInt16LE(at: entryOff + 14))
        guard rawLen <= 4096, off + compLen <= mappedData.count else { return nil }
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

  func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
    owner?.handleBleDisconnect(central, peripheral: peripheral)
  }

  func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
    owner?.handleDiscoverServices(peripheral)
  }

  func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
    owner?.handleDiscoverChars(peripheral, service: service)
  }

  func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
    owner?.handleRxValue(characteristic)
  }

  func peripheralIsReady(toSendWriteWithoutResponse peripheral: CBPeripheral) {
    owner?.handleBleReady(peripheral)
  }
}

public class MotoNavNativeModule: Module {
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
  private var targetBleId: UUID? = nil

  private var tcpConn: NWConnection?
  private var mnavReader: MnavMappedReader?

  public func definition() -> ModuleDefinition {
    Name("MotoNavNative")

    Events("onLocationFix", "onBleState", "onBleRxBytes", "onBleReady", "onTcpState", "onTcpRxBytes")

    Function("startLocation") { (activityMode: String) in
      DispatchQueue.main.async {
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
      DispatchQueue.main.async {
        self.bleAutoReconnect = true
        self.targetBleId = peripheralUuid.flatMap { UUID(uuidString: $0) }
        if self.central == nil {
          self.central = CBCentralManager(
            delegate: self.bridgeDelegate,
            queue: .main,
            options: [CBCentralManagerOptionRestoreIdentifierKey: "vn.motonav.ble.central"]
          )
        } else {
          self.startOrResumeBle()
        }
      }
    }

    Function("disconnectBle") {
      DispatchQueue.main.async {
        self.bleAutoReconnect = false
        if let p = self.targetPeripheral {
          self.central?.cancelPeripheralConnection(p)
        }
      }
    }

    Function("bleMaxWriteLen") { () -> Int in
      guard let p = self.targetPeripheral else { return 20 }
      return max(20, p.maximumWriteValueLength(for: .withoutResponse))
    }

    Function("bleCanWrite") { () -> Bool in
      return self.targetPeripheral?.canSendWriteWithoutResponse ?? false
    }

    Function("bleWriteBase64") { (b64: String) -> Bool in
      guard let p = self.targetPeripheral, let rx = self.rxChar,
            p.state == .connected, p.canSendWriteWithoutResponse,
            let data = Data(base64Encoded: b64) else {
        return false
      }
      p.writeValue(data, for: rx, type: .withoutResponse)
      return true
    }

    Function("connectTcp") { (host: String, port: Int) in
      self.tcpConn?.cancel()
      let rawPort = UInt16(max(1, min(65535, port)))
      guard let nwPort = NWEndpoint.Port(rawValue: rawPort) else { return }
      let conn = NWConnection(host: NWEndpoint.Host(host), port: nwPort, using: .tcp)
      conn.stateUpdateHandler = { [weak self] st in
        self?.sendEvent("onTcpState", ["state": "\(st)"])
      }
      self.tcpConn = conn
      self.receiveTcpLoop(conn)
      conn.start(queue: .main)
    }

    Function("disconnectTcp") {
      self.tcpConn?.cancel()
      self.tcpConn = nil
    }

    Function("tcpWriteBase64") { (b64: String) -> Bool in
      guard let conn = self.tcpConn, let data = Data(base64Encoded: b64) else { return false }
      conn.send(content: data, completion: .contentProcessed { _ in })
      return true
    }

    Function("openMnav") { (path: String) -> Bool in
      do {
        self.mnavReader = try MnavMappedReader(path: path)
        return true
      } catch {
        self.mnavReader = nil
        return false
      }
    }

    Function("getMnavTileBase64") { (tx: Int, ty: Int) -> String? in
      return self.mnavReader?.getTileBase64(tx: Int32(tx), ty: Int32(ty))
    }
  }

  private func receiveTcpLoop(_ conn: NWConnection) {
    conn.receive(minimumIncompleteLength: 1, maximumLength: 4096) { [weak self] data, _, isDone, err in
      if let d = data, !d.isEmpty {
        self?.sendEvent("onTcpRxBytes", ["b64": d.base64EncodedString()])
      }
      if err == nil && !isDone {
        self?.receiveTcpLoop(conn)
      } else {
        self?.sendEvent("onTcpState", ["state": "disconnected"])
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
    guard let loc = locations.last else { return }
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

  fileprivate func handleBleRestore(_ dict: [String: Any]) {
    if let restored = dict[CBCentralManagerRestoredStatePeripheralsKey] as? [CBPeripheral], let p = restored.first {
      targetPeripheral = p
      p.delegate = bridgeDelegate
      bleAutoReconnect = true
    }
  }

  fileprivate func handleBleState(_ c: CBCentralManager) {
    sendEvent("onBleState", ["state": "\(c.state.rawValue)"])
    if c.state == .poweredOn && bleAutoReconnect {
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
    sendEvent("onBleState", ["state": "connected", "id": peripheral.identifier.uuidString])
    peripheral.discoverServices([kServiceUuid])
  }

  fileprivate func handleBleDisconnect(_ c: CBCentralManager, peripheral: CBPeripheral) {
    rxChar = nil
    txChar = nil
    sendEvent("onBleState", ["state": "reconnecting"])
    if bleAutoReconnect {
      c.connect(peripheral, options: nil)
    }
  }

  fileprivate func handleDiscoverServices(_ peripheral: CBPeripheral) {
    for svc in peripheral.services ?? [] where svc.uuid == kServiceUuid {
      peripheral.discoverCharacteristics([kRxCharUuid, kTxCharUuid], for: svc)
    }
  }

  fileprivate func handleDiscoverChars(_ peripheral: CBPeripheral, service: CBService) {
    for ch in service.characteristics ?? [] {
      if ch.uuid == kRxCharUuid { rxChar = ch }
      if ch.uuid == kTxCharUuid {
        txChar = ch
        peripheral.setNotifyValue(true, for: ch)
      }
    }
    sendEvent("onBleReady", ["maxWriteLen": max(20, peripheral.maximumWriteValueLength(for: .withoutResponse))])
  }

  fileprivate func handleRxValue(_ characteristic: CBCharacteristic) {
    if let d = characteristic.value, !d.isEmpty {
      sendEvent("onBleRxBytes", ["b64": d.base64EncodedString()])
    }
  }

  fileprivate func handleBleReady(_ peripheral: CBPeripheral) {
    sendEvent("onBleReady", ["maxWriteLen": max(20, peripheral.maximumWriteValueLength(for: .withoutResponse))])
  }
}
