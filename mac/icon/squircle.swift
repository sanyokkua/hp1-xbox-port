// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
// Turns a game's own picture into a macOS app icon: a 1024 x 1024 PNG with rounded corners.
// Usage: icontool <input png> <output png>

import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

let canvasSide = 1024
let tileSide: CGFloat = 824          // Apple's icon grid: 100 points of margin on every side
let cornerShare: CGFloat = 0.225

func fail(_ message: String, code: Int32) -> Never {
    FileHandle.standardError.write(Data((message + "\n").utf8))
    exit(code)
}

func failUsage() -> Never {
    fail("usage: icontool <input png> <output png>", code: 2)
}

func makeContext(width: Int, height: Int) -> CGContext {
    guard let space = CGColorSpace(name: CGColorSpace.sRGB),
          let context = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8,
                                  bytesPerRow: width * 4, space: space,
                                  bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
    else { fail("icontool: cannot create a bitmap", code: 1) }
    return context
}

func loadImage(_ path: String) -> CGImage {
    let url = URL(fileURLWithPath: path) as CFURL
    guard let source = CGImageSourceCreateWithURL(url, nil),
          let image = CGImageSourceCreateImageAtIndex(source, 0, nil)
    else { failUsage() }
    return image
}

/// Marks each pixel that is neither nearly transparent nor nearly black. Row 0 is the top row.
func litPixels(of image: CGImage) -> [[Bool]] {
    let width = image.width, height = image.height
    let context = makeContext(width: width, height: height)
    context.draw(image, in: CGRect(x: 0, y: 0, width: width, height: height))
    guard let data = context.data else { fail("icontool: cannot read the pixels", code: 1) }
    let bytes = data.bindMemory(to: UInt8.self, capacity: width * height * 4)
    return (0..<height).map { y in
        (0..<width).map { x in
            let i = (y * width + x) * 4
            return bytes[i + 3] > 16 && Int(bytes[i]) + Int(bytes[i + 1]) + Int(bytes[i + 2]) > 60
        }
    }
}

/// The box round the art: rows and columns with more than 2 % lit. Nil if there are none.
func artBox(_ lit: [[Bool]]) -> CGRect? {
    let height = lit.count, width = lit[0].count
    let rows = (0..<height).filter { y in lit[y].filter { $0 }.count * 50 > width }
    let columns = (0..<width).filter { x in lit.filter { $0[x] }.count * 50 > height }
    guard let top = rows.first, let bottom = rows.last,
          let left = columns.first, let right = columns.last else { return nil }
    return CGRect(x: left, y: top, width: right - left + 1, height: bottom - top + 1)
}

/// Art is round when all four corners of its box, a little way in, are dark.
func isRound(_ lit: [[Bool]], box: CGRect) -> Bool {
    let shares: [CGFloat] = [0.06, 0.94]
    return shares.allSatisfy { down in
        shares.allSatisfy { across in
            !lit[Int(box.minY + box.height * down)][Int(box.minX + box.width * across)]
        }
    }
}

/// The square of the picture that the icon shows, measured from the top left.
func cutSquare(of image: CGImage) -> CGRect {
    let lit = litPixels(of: image)
    let found = artBox(lit)
    let box = found ?? CGRect(x: 0, y: 0, width: image.width, height: image.height)
    var side = min(box.width, box.height)
    if found != nil && isRound(lit, box: box) {
        // The square inside the disc, 2 % larger because the rounded corners trim it.
        side *= 1.02 / CGFloat(2).squareRoot()
    }
    return CGRect(x: box.midX - side / 2, y: box.midY - side / 2, width: side, height: side)
}

func drawIcon(_ image: CGImage, showing square: CGRect) -> CGImage {
    let context = makeContext(width: canvasSide, height: canvasSide)
    let margin = (CGFloat(canvasSide) - tileSide) / 2
    let tile = CGRect(x: margin, y: margin, width: tileSide, height: tileSide)
    let radius = tileSide * cornerShare
    context.addPath(CGPath(roundedRect: tile, cornerWidth: radius, cornerHeight: radius, transform: nil))
    context.clip()
    context.interpolationQuality = .high
    // CoreGraphics counts y from the bottom, the square counts it from the top.
    let scale = tileSide / square.width
    let below = CGFloat(image.height) - square.maxY
    context.draw(image, in: CGRect(x: margin - square.minX * scale, y: margin - below * scale,
                                   width: CGFloat(image.width) * scale,
                                   height: CGFloat(image.height) * scale))
    guard let icon = context.makeImage() else { fail("icontool: cannot draw the icon", code: 1) }
    return icon
}

func savePNG(_ image: CGImage, to path: String) {
    let url = URL(fileURLWithPath: path) as CFURL
    let type = UTType.png.identifier as CFString
    guard let target = CGImageDestinationCreateWithURL(url, type, 1, nil)
    else { fail("icontool: cannot write \(path)", code: 1) }
    CGImageDestinationAddImage(target, image, nil)
    if !CGImageDestinationFinalize(target) { fail("icontool: cannot write \(path)", code: 1) }
}

let arguments = CommandLine.arguments
if arguments.count != 3 { failUsage() }
let picture = loadImage(arguments[1])
let square = cutSquare(of: picture)
if square.width < 1 { fail("icontool: the picture cannot be cut", code: 1) }
savePNG(drawIcon(picture, showing: square), to: arguments[2])
