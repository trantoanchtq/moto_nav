require 'json'

package = JSON.parse(File.read(File.join(__dir__, '..', 'package.json')))

Pod::Spec.new do |s|
  s.name           = 'MotoNavNative'
  s.version        = package['version']
  s.summary        = 'Thin native CoreLocation, CoreBluetooth, mmap .mnav & NWConnection module for MotoNav v2.1'
  s.homepage       = 'https://github.com/trantoanchtq/moto_nav'
  s.license        = 'MIT'
  s.author         = 'TOAN'
  s.platforms      = { :ios => '15.1' }
  s.source         = { :git => '' }
  s.source_files   = '**/*.{h,m,mm,swift}'
  s.resources      = ['Resources/*.mnav', 'Resources/*.bin']
  s.frameworks     = 'CoreLocation', 'CoreBluetooth', 'Network', 'MapKit'
  s.dependency     'ExpoModulesCore'
end
