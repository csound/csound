/*
 
 TrappedGeneratorViewController.swift
 
 Nikhil Singh, Dr. Richard Boulanger
 Adapted from the Csound iOS Examples by Steven Yi and Victor Lazzarini

 This file is part of Csound iOS SwiftExamples.

 The Csound for iOS Library is free software; you can redistribute it
 and/or modify it under the terms of the GNU Lesser General Public
 License as published by the Free Software Foundation; either
 version 2.1 of the License, or (at your option) any later version.

 Csound is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU Lesser General Public License for more details.
    
 You should have received a copy of the GNU Lesser General Public
 License along with Csound; if not, write to the Free Software
 Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA
 
 */

import UIKit
import AVFoundation

class TrappedGeneratorViewController: BaseCsoundViewController {

    private static var isRendering = false
    private static var lastRenderSucceeded = false

    var localFileURL: URL?
    var player: AVAudioPlayer?

    override func viewDidLoad() {
        title = "06. Render: Trapped in Convert"
        super.viewDidLoad()
        let docsDirURL = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        localFileURL = docsDirURL.appendingPathComponent("trapped.wav")
    }

    // Render Trapped in Convert, using trapped.csd, to a file
    @IBAction func generateTrappedToDocumentsFolder(_ sender: UIButton) {
        if Self.isRendering {
            let alert = UIAlertController(title: "Already Rendering", message: "Please wait for the current render to finish before starting another.", preferredStyle: .alert)
            alert.addAction(UIAlertAction(title: "OK", style: .default, handler: nil))
            present(alert, animated: true, completion: nil)
            return
        }

        guard let csdPath = Bundle.main.path(forResource: "trapped", ofType: "csd"),
              let localFileURL = localFileURL else {
            return
        }

        player?.stop()
        player = nil
        Self.isRendering = true
        Self.lastRenderSucceeded = false

        let fileManager = FileManager.default
        if fileManager.fileExists(atPath: localFileURL.path) {
            do {
                try fileManager.removeItem(at: localFileURL)
            } catch {
                Self.isRendering = false
                print("Could not remove previous output: \(error.localizedDescription)")
                let alert = UIAlertController(title: "Render Failed", message: "Could not remove the previous trapped.wav. Please try again.", preferredStyle: .alert)
                alert.addAction(UIAlertAction(title: "OK", style: .default, handler: nil))
                present(alert, animated: true, completion: nil)
                return
            }
        }

        csound.stop()
        csound = CsoundObj()
        csound.add(self)
        csound.record(csdPath, toFile: localFileURL.path)
    }

    override func didReceiveMemoryWarning() {
        super.didReceiveMemoryWarning()
        // Dispose of any resources that can be recreated.
    }
    
    @IBAction func play(_ sender: UIButton) {
        if !Self.isRendering && Self.lastRenderSucceeded, let localFileURL = localFileURL {
            do {
                player = try AVAudioPlayer(contentsOf: localFileURL)
                player?.prepareToPlay()
                player?.play()
            } catch {
                print(error.localizedDescription)
            }
        } else {
            let alert = UIAlertController(title: "Not Rendered", message: "Please render the file before playing it.", preferredStyle: .alert)
            let defaultAction = UIAlertAction(title: "OK", style: .default, handler: nil)
            alert.addAction(defaultAction)

            present(alert, animated: true, completion: nil)
        }
    }
    
    @IBAction func stop(_ sender: UIButton) {
        if player != nil {
            if player!.isPlaying {
                player!.stop()
            }
        }
    }
    
    @IBAction func showInfo(_ sender: UIButton) {
        infoVC.preferredContentSize = CGSize(width: 300, height: 140)
        infoText = "This example demonstrates creating a virtual Csound console, and implementing a method to update this virtual console with information accessed from CsoundObj."
        displayInfo(sender)
    }
}

extension TrappedGeneratorViewController: CsoundObjListener {
    func csoundObjCompleted(_ csoundObj: CsoundObj!) {
        let result = csoundObj.diskRenderResult
        guard result != .none else {
            return
        }

        // Hop over to the main thread before touching UIKit
        DispatchQueue.main.async {
            Self.isRendering = false
            Self.lastRenderSucceeded = (result == .succeeded)

            guard self.view.window != nil else {
                return
            }

            let title = result == .succeeded ? "Render Complete" : "Render Failed"
            let message: String
            switch result {
            case .succeeded:
                message = "File generated as trapped.wav in application Documents Folder."
            case .compileFailed:
                message = "Csound could not compile trapped.csd. Check the console for details."
            case .startFailed:
                message = "Csound could not start performance. Check the console for details."
            case .performanceFailed, .none:
                message = "Csound failed while performing trapped.csd. Check the console for details."
            @unknown default:
                message = "Csound failed while performing trapped.csd. Check the console for details."
            }

            let alert = UIAlertController(title: title, message: message, preferredStyle: .alert)
            let defaultAction = UIAlertAction(title: "OK", style: .default, handler: nil)
            alert.addAction(defaultAction)

            self.present(alert, animated: true, completion: nil)
        }
    }
}
