#import <XCTest/XCTest.h>

// Relaunch the app installed by gyr run. Its Gyr event loop records the
// events in Documents/events for simulator.sh.
@interface MobileTests : XCTestCase
@end

@implementation MobileTests
- (void)testControls
{
	XCUIApplication *app = [[XCUIApplication alloc] initWithBundleIdentifier:@"com.example.Controls"];
	[app activate];
	XCTAssertTrue([app waitForState:XCUIApplicationStateRunningForeground timeout:15]);
	XCUICoordinate *a = [app coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.75)];
	XCUICoordinate *b = [app coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.35)];
	[a pressForDuration:0.1 thenDragToCoordinate:b];
	[[app coordinateWithNormalizedOffset:CGVectorMake(0.3, 0.12)] tap];
	(void)[app.keyboards.firstMatch waitForExistenceWithTimeout:5];
	[app typeText:@"k"];
	[b pressForDuration:1.0];
}

- (void)testEvents
{
	XCUIApplication *app = [[XCUIApplication alloc] initWithBundleIdentifier:@"com.example.Events"];
	// Deliver the registered scheme directly to this test app. simctl
	// openurl would prompt for permission in SpringBoard.
	[app openURL:[NSURL URLWithString:@"gyr-smoke://example/hello"]];
	XCTAssertTrue([app waitForState:XCUIApplicationStateRunningForeground timeout:15]);
	XCUICoordinate *a = [app coordinateWithNormalizedOffset:CGVectorMake(0.65, 0.25)];
	XCUICoordinate *b = [app coordinateWithNormalizedOffset:CGVectorMake(0.75, 0.70)];
	[a tap];
	[a pressForDuration:0.25 thenDragToCoordinate:b];
	// Gyr requests the keyboard when the next display tick processes
	// MouseUp. A simulator can also have a hardware keyboard connected.
	(void)[app.keyboards.firstMatch waitForExistenceWithTimeout:5];
	[app typeText:@"k"];
	[XCUIDevice.sharedDevice pressButton:XCUIDeviceButtonHome];
	XCTAssertTrue([app waitForState:XCUIApplicationStateRunningBackground timeout:15] ||
		      app.state == XCUIApplicationStateRunningBackgroundSuspended);
	[app activate];
	XCTAssertTrue([app waitForState:XCUIApplicationStateRunningForeground timeout:15]);
}
@end
