import Foundation
import XCTest
@testable import RaceBrickCore

final class MockURLProtocol: URLProtocol {
    static var handler: ((URLRequest) throws -> (HTTPURLResponse, Data))?

    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        guard let handler = Self.handler else {
            client?.urlProtocol(self, didFailWithError: URLError(.badServerResponse))
            return
        }
        do {
            let (response, data) = try handler(request)
            client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            client?.urlProtocol(self, didLoad: data)
            client?.urlProtocolDidFinishLoading(self)
        } catch {
            client?.urlProtocol(self, didFailWithError: error)
        }
    }

    override func stopLoading() {}
}

final class SessionCSVTests: XCTestCase {
    private func makeAPI() -> CloudAPI {
        let cfg = URLSessionConfiguration.ephemeral
        cfg.protocolClasses = [MockURLProtocol.self]
        return CloudAPI(baseURL: URL(string: "https://example.test")!, configuration: cfg)
    }

    override func tearDown() {
        MockURLProtocol.handler = nil
        super.tearDown()
    }

    private func httpResponse(_ url: URL, _ code: Int) -> HTTPURLResponse {
        HTTPURLResponse(url: url, statusCode: code, httpVersion: "HTTP/1.1",
                        headerFields: ["Content-Type": "text/csv; charset=utf-8"])!
    }

    func testSessionCSVRequestAndRawBytes() async throws {
        let raw = Data("timestamp,lap,elapsed,lat,lon,speed\r\n1,1,0.04,31.23,121.47,12.5\r\n".utf8)
        var seen: URLRequest?
        MockURLProtocol.handler = { req in
            seen = req
            return (self.httpResponse(req.url!, 200), raw)
        }
        let api = makeAPI()
        let data = try await api.sessionCSV(uid: "esp32s3-774ED0", sessionRef: "15", token: "tok-123")
        XCTAssertEqual(data, raw)
        let req = try XCTUnwrap(seen)
        XCTAssertEqual(req.httpMethod, "GET")
        XCTAssertEqual(req.url?.absoluteString,
                       "https://example.test/api/platform/devices/esp32s3-774ED0/sessions/15/csv")
        XCTAssertEqual(req.value(forHTTPHeaderField: "Authorization"), "Bearer tok-123")
        XCTAssertEqual(req.value(forHTTPHeaderField: "Accept"), "text/csv")
    }

    func testSessionCSVEncodesPathSegments() async throws {
        var seenURL: URL?
        MockURLProtocol.handler = { req in
            seenURL = req.url
            return (self.httpResponse(req.url!, 200), Data("a,b\n".utf8))
        }
        let api = makeAPI()
        _ = try await api.sessionCSV(uid: "dev/one x", sessionRef: "id/2?a#b", token: "t")
        XCTAssertEqual(seenURL?.absoluteString,
                       "https://example.test/api/platform/devices/dev%2Fone%20x/sessions/id%2F2%3Fa%23b/csv")
    }

    func testSessionCSVHTTPErrorTruncatesDetail() async {
        let longBody = String(repeating: "x", count: 500)
        MockURLProtocol.handler = { req in
            (self.httpResponse(req.url!, 404), Data(longBody.utf8))
        }
        let api = makeAPI()
        do {
            _ = try await api.sessionCSV(uid: "u", sessionRef: "1", token: "t")
            XCTFail("expected error")
        } catch let error as CloudAPIError {
            guard case .http(let code, let detail) = error else {
                XCTFail("unexpected error: \(error)")
                return
            }
            XCTAssertEqual(code, 404)
            XCTAssertEqual(detail.count, 300)
        } catch {
            XCTFail("unexpected error: \(error)")
        }
    }

    func testSessionCSVTransportError() async {
        MockURLProtocol.handler = { _ in throw URLError(.notConnectedToInternet) }
        let api = makeAPI()
        do {
            _ = try await api.sessionCSV(uid: "u", sessionRef: "1", token: "t")
            XCTFail("expected error")
        } catch let error as CloudAPIError {
            guard case .transport(let detail) = error else {
                XCTFail("unexpected error: \(error)")
                return
            }
            XCTAssertFalse(detail.isEmpty)
        } catch {
            XCTFail("unexpected error: \(error)")
        }
    }

    func testSessionCSVConvenienceOverloadUsesSlot() async throws {
        var seenURL: URL?
        let envelope = SessionEnvelope(localSlot: 7, hash: "h", revision: 1, deleted: false,
                                       updatedAt: 0, trackLocalId: 1, trackName: "Kart",
                                       startEpoch: nil, durationMs: nil, laps: 1,
                                       bestLap: nil, bestTime: nil, summary: nil)
        MockURLProtocol.handler = { req in
            seenURL = req.url
            return (self.httpResponse(req.url!, 200), Data("csv".utf8))
        }
        let api = makeAPI()
        let data = try await api.sessionCSV(uid: "u", session: envelope, token: "t")
        XCTAssertEqual(data, Data("csv".utf8))
        XCTAssertEqual(seenURL?.path, "/api/platform/devices/u/sessions/7/csv")
    }

    func testSessionConfigurationTimeoutsForCSV() {
        let base = URLSessionConfiguration.ephemeral
        base.protocolClasses = [MockURLProtocol.self]
        base.timeoutIntervalForResource = 5
        let jsonCfg = CloudAPI.sessionConfiguration(from: base, request: 20, resource: 90)
        XCTAssertEqual(jsonCfg.timeoutIntervalForRequest, 20)
        XCTAssertEqual(jsonCfg.timeoutIntervalForResource, 90)
        let csvCfg = CloudAPI.sessionConfiguration(from: base, request: 120, resource: 300)
        XCTAssertEqual(csvCfg.timeoutIntervalForRequest, 120)
        XCTAssertEqual(csvCfg.timeoutIntervalForResource, 300)
        XCTAssertEqual(csvCfg.protocolClasses?.count, 1)
        // Copies are independent: the CSV config must not mutate the base config.
        XCTAssertEqual(base.timeoutIntervalForResource, 5)
    }

    func testExportFileNameSanitizes() {
        XCTAssertEqual(SessionCSVExport.fileName(trackName: "Shanghai Kart", slot: 15),
                       "racebrick-Shanghai-Kart-L15.csv")
        XCTAssertEqual(SessionCSVExport.fileName(trackName: "康桥/赛道 ? ", slot: 3),
                       "racebrick-康桥-赛道-L3.csv")
        XCTAssertEqual(SessionCSVExport.fileName(trackName: "   ", slot: 4),
                       "racebrick-session-L4.csv")
        XCTAssertEqual(SessionCSVExport.sanitize("a/b\\c:d*e"), "a-b-c-d-e")
        XCTAssertLessThanOrEqual(SessionCSVExport.sanitize(String(repeating: "长", count: 80)).count, 40)
    }
}
