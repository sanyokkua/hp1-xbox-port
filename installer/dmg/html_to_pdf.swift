// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
// Prints an HTML page into a PDF (A4) with WebKit; links stay links.   html_to_pdf <in.html> <out.pdf>

import AppKit
import WebKit

let paper = NSRect(x: 0, y: 0, width: 595, height: 842)

final class Printer: NSObject, WKNavigationDelegate {
    let out: URL
    let window = NSWindow(contentRect: paper, styleMask: [], backing: .buffered, defer: false)   // never shown; printing needs one
    let view = WKWebView(frame: paper)

    init(page: String, out: URL) {
        self.out = out
        super.init()
        window.contentView = view
        view.navigationDelegate = self
        view.loadHTMLString(page, baseURL: nil)
    }

    func webView(_ view: WKWebView, didFinish navigation: WKNavigation!) {
        // a picture may still be decoding when the page has loaded: it would be an empty space in the PDF
        view.callAsyncJavaScript("await Promise.all([...document.images].map(i => i.decode()))", arguments: [:], in: nil, in: .page) { result in
            if case .failure = result { exit(4) }
            self.printPage()
        }
    }

    func printPage() {
        let info = NSPrintInfo()
        info.paperSize = paper.size
        (info.topMargin, info.bottomMargin, info.leftMargin, info.rightMargin) = (45, 45, 50, 50)
        info.jobDisposition = .save
        info.dictionary()[NSPrintInfo.AttributeKey.jobSavingURL] = out
        let job = view.printOperation(with: info)
        job.showsPrintPanel = false
        job.showsProgressPanel = false
        job.view?.frame = paper
        job.runModal(for: window, delegate: self, didRun: #selector(done(_:success:context:)), contextInfo: nil)
    }

    @objc func done(_ job: NSPrintOperation, success: Bool, context: UnsafeMutableRawPointer?) { exit(success ? 0 : 1) }
}

let arguments = CommandLine.arguments
guard arguments.count == 3, let page = try? String(contentsOfFile: arguments[1], encoding: .utf8) else {
    FileHandle.standardError.write(Data("usage: html_to_pdf <in.html> <out.pdf>\n".utf8))
    exit(2)
}
let app = NSApplication.shared
app.setActivationPolicy(.prohibited)
let printer = Printer(page: page, out: URL(fileURLWithPath: arguments[2]))
DispatchQueue.main.asyncAfter(deadline: .now() + 60) { exit(3) }      // WebKit never answered
app.run()
