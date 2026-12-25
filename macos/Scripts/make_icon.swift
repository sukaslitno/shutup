import AppKit
import Foundation

guard CommandLine.arguments.count == 2 || CommandLine.arguments.count == 3 else {
    fputs("Usage: make_icon.swift <output_iconset_dir> [source_image_png]\n", stderr)
    exit(1)
}

let iconsetURL = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
let sourceImage: NSImage? = CommandLine.arguments.count == 3
    ? NSImage(contentsOfFile: CommandLine.arguments[2])
    : nil

try FileManager.default.createDirectory(at: iconsetURL, withIntermediateDirectories: true)

let specs: [(name: String, pixels: Int)] = [
    ("icon_16x16.png", 16),
    ("icon_16x16@2x.png", 32),
    ("icon_32x32.png", 32),
    ("icon_32x32@2x.png", 64),
    ("icon_128x128.png", 128),
    ("icon_128x128@2x.png", 256),
    ("icon_256x256.png", 256),
    ("icon_256x256@2x.png", 512),
    ("icon_512x512.png", 512),
]

func renderIcon(pixels: Int, source: NSImage?) -> Data {
    let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil,
        pixelsWide: pixels,
        pixelsHigh: pixels,
        bitsPerSample: 8,
        samplesPerPixel: 4,
        hasAlpha: true,
        isPlanar: false,
        colorSpaceName: .deviceRGB,
        bytesPerRow: 0,
        bitsPerPixel: 0
    )!

    NSGraphicsContext.saveGraphicsState()
    let ctx = NSGraphicsContext(bitmapImageRep: rep)!
    ctx.imageInterpolation = .high
    NSGraphicsContext.current = ctx

    let s = CGFloat(pixels)
    let inset = s * 0.095
    let rect = NSRect(x: inset, y: inset, width: s - inset * 2, height: s - inset * 2)
    let radius = rect.width * 0.225
    let squircle = NSBezierPath(roundedRect: rect, xRadius: radius, yRadius: radius)

    if let source {
        // Source is already an extracted transparent squircle (assets/logo.png); draw cleanly inside macOS HIG grid.
        let shadow = NSShadow()
        shadow.shadowColor = NSColor(calibratedWhite: 0.0, alpha: 0.28)
        shadow.shadowOffset = NSSize(width: 0, height: -s * 0.014)
        shadow.shadowBlurRadius = s * 0.028
        shadow.set()
        source.draw(in: rect, from: .zero, operation: .sourceOver, fraction: 1.0)
    } else {
        let gradient = NSGradient(
            starting: NSColor(calibratedWhite: 0.18, alpha: 1.0),
            ending: NSColor(calibratedWhite: 0.08, alpha: 1.0)
        )!
        gradient.draw(in: squircle, angle: -90)
        NSColor(calibratedWhite: 1.0, alpha: 0.14).setStroke()
        squircle.lineWidth = max(1.0, s * 0.012)
        squircle.stroke()

        let pointSize = s * 0.44
        let cfg = NSImage.SymbolConfiguration(pointSize: pointSize, weight: .semibold)
            .applying(.init(paletteColors: [.white]))
        if let sym = NSImage(systemSymbolName: "mic.slash.fill", accessibilityDescription: nil)?
            .withSymbolConfiguration(cfg) {
            let symSize = sym.size
            let drawRect = NSRect(
                x: (s - symSize.width) / 2.0,
                y: (s - symSize.height) / 2.0,
                width: symSize.width,
                height: symSize.height
            )
            sym.draw(in: drawRect)
        }
    }

    NSGraphicsContext.restoreGraphicsState()
    return rep.representation(using: .png, properties: [:])!
}

for spec in specs {
    let data = renderIcon(pixels: spec.pixels, source: sourceImage)
    try data.write(to: iconsetURL.appendingPathComponent(spec.name))
}
