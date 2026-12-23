import ExpoModulesCore
import MapKit
import UIKit

private final class MotoNavAlertAnnotation: MKPointAnnotation {
  var signType: Int = 1
}

private final class MotoNavDestAnnotation: MKPointAnnotation {}

public final class MotoNavMapView: ExpoView, MKMapViewDelegate, UIGestureRecognizerDelegate {
  let onMapTap = EventDispatcher()
  private let mapView = MKMapView()

  private var centerLat: Double = 21.0285
  private var centerLon: Double = 105.8542
  private var focusSeq: Int = 0
  private var lastFocusSeq: Int = -1

  private var pinLat: Double = 999.0
  private var pinLon: Double = 999.0
  private var pinTitle: String = "Điểm đến"
  private var destAnnotation: MotoNavDestAnnotation? = nil

  private var routeCoordsJson: String = ""
  private var appliedRouteJson: String = ""
  private var routeOverlay: MKPolyline? = nil
  private var pendingFitRoute: Bool = false

  private var alertsJson: String = ""
  private var appliedAlertsJson: String = ""
  private var alertAnnotations: [MotoNavAlertAnnotation] = []

  required public init(appContext: AppContext? = nil) {
    super.init(appContext: appContext)
    mapView.delegate = self
    mapView.showsCompass = true
    mapView.showsScale = true
    mapView.isRotateEnabled = false
    mapView.showsUserLocation = true
    mapView.setRegion(
      MKCoordinateRegion(
        center: CLLocationCoordinate2D(latitude: 21.0285, longitude: 105.8542),
        latitudinalMeters: 6000,
        longitudinalMeters: 6000
      ),
      animated: false
    )
    let tap = UITapGestureRecognizer(target: self, action: #selector(handleMapTap(_:)))
    tap.cancelsTouchesInView = false
    tap.delegate = self
    // Double tap zooms the map, so it must not drop a pin as well
    let doubleTap = UITapGestureRecognizer(target: nil, action: nil)
    doubleTap.numberOfTapsRequired = 2
    doubleTap.cancelsTouchesInView = false
    doubleTap.delegate = self
    tap.require(toFail: doubleTap)
    mapView.addGestureRecognizer(doubleTap)
    mapView.addGestureRecognizer(tap)
    addSubview(mapView)
  }

  deinit {
    mapView.showsUserLocation = false
    mapView.delegate = nil
    mapView.removeOverlays(mapView.overlays)
    mapView.removeAnnotations(mapView.annotations)
  }

  public override func layoutSubviews() {
    super.layoutSubviews()
    mapView.frame = bounds
    if pendingFitRoute, let poly = routeOverlay, bounds.width > 10, bounds.height > 10 {
      pendingFitRoute = false
      fitRoute(poly)
    }
  }

  /// Touching a camera or the destination flag opens its label instead of moving the pin.
  public func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldReceive touch: UITouch) -> Bool {
    var view = touch.view
    while let current = view, current !== mapView {
      if current is MKAnnotationView { return false }
      view = current.superview
    }
    return true
  }

  /// The map keeps its own pan, zoom and selection gestures.
  public func gestureRecognizer(
    _ gestureRecognizer: UIGestureRecognizer,
    shouldRecognizeSimultaneouslyWith otherGestureRecognizer: UIGestureRecognizer
  ) -> Bool {
    return true
  }

  @objc private func handleMapTap(_ gr: UITapGestureRecognizer) {
    guard gr.state == .ended else { return }
    let pt = gr.location(in: mapView)
    let coord = mapView.convert(pt, toCoordinateFrom: mapView)
    guard abs(coord.latitude) <= 85.0, abs(coord.longitude) <= 180.0 else { return }
    onMapTap([
      "lat": coord.latitude,
      "lon": coord.longitude,
    ])
  }

  func setCenterLat(_ value: Double) { centerLat = value }
  func setCenterLon(_ value: Double) { centerLon = value }
  func setFocusSeq(_ value: Int) { focusSeq = value }
  func setPinLat(_ value: Double) { pinLat = value }
  func setPinLon(_ value: Double) { pinLon = value }
  func setPinTitle(_ value: String) { pinTitle = value }
  func setRouteCoordsJson(_ value: String) { routeCoordsJson = value }
  func setAlertsJson(_ value: String) { alertsJson = value }
  func setShowsUserLocation(_ value: Bool) { mapView.showsUserLocation = value }

  private func fitRoute(_ poly: MKPolyline) {
    let rect = poly.boundingMapRect
    guard !rect.isNull && !rect.isEmpty else { return }
    mapView.setVisibleMapRect(
      rect,
      edgePadding: UIEdgeInsets(top: 84, left: 36, bottom: 220, right: 36),
      animated: true
    )
  }

  func applyPendingUpdates() {
    // Re-center only when focusSeq changes so panning never snaps back
    if focusSeq != lastFocusSeq, abs(centerLat) <= 85.0, abs(centerLon) <= 180.0 {
      lastFocusSeq = focusSeq
      let region = MKCoordinateRegion(
        center: CLLocationCoordinate2D(latitude: centerLat, longitude: centerLon),
        latitudinalMeters: 1800,
        longitudinalMeters: 1800
      )
      mapView.setRegion(region, animated: focusSeq > 1)
    }

    // Destination pin
    if abs(pinLat) <= 85.0 && abs(pinLon) <= 180.0 {
      let coord = CLLocationCoordinate2D(latitude: pinLat, longitude: pinLon)
      if let ann = destAnnotation {
        ann.coordinate = coord
        ann.title = pinTitle.isEmpty ? "Điểm đến" : pinTitle
      } else {
        let ann = MotoNavDestAnnotation()
        ann.coordinate = coord
        ann.title = pinTitle.isEmpty ? "Điểm đến" : pinTitle
        destAnnotation = ann
        mapView.addAnnotation(ann)
      }
    } else if let ann = destAnnotation {
      mapView.removeAnnotation(ann)
      destAnnotation = nil
    }

    // Route polyline
    if routeCoordsJson != appliedRouteJson {
      appliedRouteJson = routeCoordsJson
      if let old = routeOverlay {
        mapView.removeOverlay(old)
        routeOverlay = nil
      }
      pendingFitRoute = false
      if let data = routeCoordsJson.data(using: .utf8),
         let raw = try? JSONSerialization.jsonObject(with: data) as? [[Double]],
         raw.count >= 2 {
        var coords: [CLLocationCoordinate2D] = []
        coords.reserveCapacity(raw.count)
        for pair in raw where pair.count >= 2 {
          let la = pair[0]
          let lo = pair[1]
          if abs(la) <= 85.0 && abs(lo) <= 180.0 {
            coords.append(CLLocationCoordinate2D(latitude: la, longitude: lo))
          }
        }
        if coords.count >= 2 {
          let poly = MKPolyline(coordinates: &coords, count: coords.count)
          routeOverlay = poly
          mapView.addOverlay(poly)
          if bounds.width > 10 && bounds.height > 10 {
            fitRoute(poly)
          } else {
            pendingFitRoute = true
          }
        }
      }
    }

    // Alert pins (cameras + no-moto)
    if alertsJson != appliedAlertsJson {
      appliedAlertsJson = alertsJson
      if !alertAnnotations.isEmpty {
        mapView.removeAnnotations(alertAnnotations)
        alertAnnotations.removeAll()
      }
      if let data = alertsJson.data(using: .utf8),
         let raw = try? JSONSerialization.jsonObject(with: data) as? [[String: Any]] {
        for item in raw.prefix(60) {
          guard let la = item["lat"] as? Double,
                let lo = item["lon"] as? Double,
                abs(la) <= 85.0,
                abs(lo) <= 180.0 else { continue }
          let ann = MotoNavAlertAnnotation()
          ann.coordinate = CLLocationCoordinate2D(latitude: la, longitude: lo)
          ann.signType = (item["type"] as? Int) ?? 1
          ann.title = (item["title"] as? String) ?? "Cảnh báo"
          alertAnnotations.append(ann)
        }
        if !alertAnnotations.isEmpty {
          mapView.addAnnotations(alertAnnotations)
        }
      }
    }
  }

  public func mapView(_ mapView: MKMapView, rendererFor overlay: MKOverlay) -> MKOverlayRenderer {
    if let poly = overlay as? MKPolyline {
      let r = MKPolylineRenderer(polyline: poly)
      r.strokeColor = UIColor(red: 180.0 / 255.0, green: 83.0 / 255.0, blue: 47.0 / 255.0, alpha: 0.94)
      r.lineWidth = 5.5
      r.lineCap = .round
      r.lineJoin = .round
      return r
    }
    return MKOverlayRenderer(overlay: overlay)
  }

  public func mapView(_ mapView: MKMapView, viewFor annotation: MKAnnotation) -> MKAnnotationView? {
    if annotation is MKUserLocation { return nil }
    if annotation is MotoNavDestAnnotation {
      let id = "motonav_dest"
      let v = (mapView.dequeueReusableAnnotationView(withIdentifier: id) as? MKMarkerAnnotationView)
        ?? MKMarkerAnnotationView(annotation: annotation, reuseIdentifier: id)
      v.annotation = annotation
      v.markerTintColor = UIColor(red: 180.0 / 255.0, green: 83.0 / 255.0, blue: 47.0 / 255.0, alpha: 1.0)
      v.glyphImage = UIImage(systemName: "flag.fill")
      v.displayPriority = .required
      v.canShowCallout = true
      return v
    }
    if let alert = annotation as? MotoNavAlertAnnotation {
      let id = "motonav_alert"
      let v = (mapView.dequeueReusableAnnotationView(withIdentifier: id) as? MKMarkerAnnotationView)
        ?? MKMarkerAnnotationView(annotation: annotation, reuseIdentifier: id)
      v.annotation = annotation
      if alert.signType == 6 {
        v.markerTintColor = UIColor(red: 217.0 / 255.0, green: 119.0 / 255.0, blue: 6.0 / 255.0, alpha: 0.95)
        v.glyphImage = UIImage(systemName: "nosign")
      } else {
        v.markerTintColor = UIColor(red: 163.0 / 255.0, green: 48.0 / 255.0, blue: 43.0 / 255.0, alpha: 0.95)
        v.glyphImage = UIImage(systemName: "camera.fill")
      }
      v.displayPriority = .defaultLow
      v.canShowCallout = true
      return v
    }
    return nil
  }
}
