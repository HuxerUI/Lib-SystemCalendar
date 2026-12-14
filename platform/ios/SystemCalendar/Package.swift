// swift-tools-version: 5.9

import PackageDescription

let package = Package(
    name: "Lib-SystemCalendar",
    platforms: [
        .iOS(.v15),
    ],
    products: [
        .library(
            name: "SystemCalendar",
            targets: ["SystemCalendar"]
        ),
    ],
    targets: [
        .target(name: "SystemCalendar"),
    ]
)
