import XCTest

final class NexaMachineRecoveryUITests: XCTestCase {
    func testWorkspaceRecoversAfterBackgroundAndProcessTermination() {
        let app = XCUIApplication()
        app.launch()

        XCTAssertTrue(app.navigationBars["Nexa Machine"].waitForExistence(timeout: 30))
        XCTAssertTrue(
            app.staticTexts["nexa-app-status"].waitForExistence(timeout: 30) && app.staticTexts["nexa-app-status"].label == "Ready · recovery checked",
            "The VM session should initialize before the app is backgrounded."
        )

        // The app persists its VM+disk snapshot when the scene enters background.
        XCUIDevice.shared.press(.home)
        sleep(3)
        app.terminate()

        let relaunched = XCUIApplication()
        relaunched.launch()
        XCTAssertTrue(relaunched.navigationBars["Nexa Machine"].waitForExistence(timeout: 30))
        XCTAssertTrue(
            relaunched.staticTexts["nexa-app-status"].waitForExistence(timeout: 30) && relaunched.staticTexts["nexa-app-status"].label == "Workspace restored",
            "A clean process relaunch should restore the bundle saved on background."
        )
    }
}
