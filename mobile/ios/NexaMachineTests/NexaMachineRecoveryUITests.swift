import XCTest

final class NexaMachineRecoveryUITests: XCTestCase {
    func testWorkspaceRecoversAfterBackgroundAndProcessTermination() {
        let app = XCUIApplication()
        app.launch()

        XCTAssertTrue(app.navigationBars["Nexa Machine"].waitForExistence(timeout: 30))
        let initialStatus = app.staticTexts["nexa-app-status"]
        XCTAssertTrue(initialStatus.waitForExistence(timeout: 30))
        let readyPredicate = NSPredicate(format: "label == %@", "Ready · recovery checked")
        expectation(for: readyPredicate, evaluatedWith: initialStatus)
        waitForExpectations(timeout: 30)
        XCTAssertEqual(initialStatus.label, "Ready · recovery checked",
                       "The VM session should initialize before the app is backgrounded.")

        // The scene-background save is synchronous on the app's main actor.
        // Wait for the simulator to finish transitioning before terminating.
        XCUIDevice.shared.press(.home)
        XCTAssertTrue(app.wait(for: .runningBackground, timeout: 15),
                      "The app should reach background before process termination.")
        sleep(2)
        app.terminate()

        let relaunched = XCUIApplication()
        relaunched.launch()
        XCTAssertTrue(relaunched.navigationBars["Nexa Machine"].waitForExistence(timeout: 30))
        let recoveredStatus = relaunched.staticTexts["nexa-app-status"]
        XCTAssertTrue(recoveredStatus.waitForExistence(timeout: 30))
        let restoredPredicate = NSPredicate(format: "label == %@", "Workspace restored")
        expectation(for: restoredPredicate, evaluatedWith: recoveredStatus)
        waitForExpectations(timeout: 30)
        XCTAssertEqual(recoveredStatus.label, "Workspace restored",
                       "Relaunch should restore the saved VM bundle; status was: \(recoveredStatus.label)")
    }
}
