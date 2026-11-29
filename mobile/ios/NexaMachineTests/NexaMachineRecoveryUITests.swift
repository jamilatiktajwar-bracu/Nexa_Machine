import XCTest

final class NexaMachineRecoveryUITests: XCTestCase {
    func testWorkspaceRecoversAfterBackgroundAndProcessTermination() {
        let app = XCUIApplication()
        app.launch()

        XCTAssertTrue(app.staticTexts["Nexa Machine"].waitForExistence(timeout: 30))
        XCTAssertTrue(
            app.staticTexts["Ready · recovery checked"].waitForExistence(timeout: 30),
            "The VM session should initialize before the app is backgrounded."
        )

        // The app persists its VM+disk snapshot when the scene enters background.
        XCUIDevice.shared.press(.home)
        sleep(3)
        app.terminate()

        let relaunched = XCUIApplication()
        relaunched.launch()
        XCTAssertTrue(relaunched.staticTexts["Nexa Machine"].waitForExistence(timeout: 30))
        XCTAssertTrue(
            relaunched.staticTexts["Workspace restored"].waitForExistence(timeout: 30),
            "A clean process relaunch should restore the bundle saved on background."
        )
    }
}
