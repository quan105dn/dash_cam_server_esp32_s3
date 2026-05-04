#!/bin/bash

# Test HTTP 206 Partial Content for DashCam Video API
# Usage: ./test_http206.sh

DASHCAM_IP="192.168.1.1"
PORT="9080"
BASE_URL="http://${DASHCAM_IP}:${PORT}/api/v1"

echo "═══════════════════════════════════════════════════════"
echo "   DashCam HTTP 206 Partial Content Test"
echo "═══════════════════════════════════════════════════════"
echo ""

# Step 1: Get video files list
echo "📋 Step 1: Getting video files list..."
VIDEO_LIST=$(curl -s "${BASE_URL}/video-files")
echo "$VIDEO_LIST" | python3 -m json.tool 2>/dev/null || echo "$VIDEO_LIST"
echo ""

# Extract first video filename
FILENAME=$(echo "$VIDEO_LIST" | python3 -c "import sys, json; data=json.load(sys.stdin); print(data['files'][0]['filename'])" 2>/dev/null)

if [ -z "$FILENAME" ]; then
    echo "❌ No video files found on DashCam!"
    exit 1
fi

echo "🎥 Testing with video: $FILENAME"
echo "───────────────────────────────────────────────────────"
echo ""

# Step 2: Test full file request (no Range header)
echo "🔹 Test 1: Full file request (HTTP 200 expected)"
echo "   Request: GET /video-files/$FILENAME"
echo "   Headers: (no Range header)"
echo ""
curl -s -o /dev/null -D - "${BASE_URL}/video-files/${FILENAME}" 2>/dev/null | grep -E "HTTP|Content-Length|Accept-Ranges|Content-Type|Content-Disposition|Cache-Control"
echo ""
echo "───────────────────────────────────────────────────────"
echo ""

# Step 3: Test Range request - first 1MB
echo "🔹 Test 2: Range request - first 1MB (HTTP 206 expected)"
echo "   Request: GET /video-files/$FILENAME"
echo "   Headers: Range: bytes=0-1048575"
echo ""
curl -H "Range: bytes=0-1048575" -s -o /dev/null -D - "${BASE_URL}/video-files/${FILENAME}" 2>/dev/null | grep -E "HTTP|Content-Length|Content-Range|Accept-Ranges"
echo ""
echo "───────────────────────────────────────────────────────"
echo ""

# Step 4: Test Range request - from 1MB to end
echo "🔹 Test 3: Range request - from 1MB to end (HTTP 206 expected)"
echo "   Request: GET /video-files/$FILENAME"
echo "   Headers: Range: bytes=1048576-"
echo ""
curl -H "Range: bytes=1048576-" -s -o /dev/null -D - "${BASE_URL}/video-files/${FILENAME}" 2>/dev/null | grep -E "HTTP|Content-Length|Content-Range|Accept-Ranges"
echo ""
echo "───────────────────────────────────────────────────────"
echo ""

# Step 5: Test Range request - last 10KB (suffix-byte-range)
echo "🔹 Test 4: Range request - last 10KB (HTTP 206 expected)"
echo "   Request: GET /video-files/$FILENAME"
echo "   Headers: Range: bytes=-10240"
echo ""
curl -H "Range: bytes=-10240" -s -o /dev/null -D - "${BASE_URL}/video-files/${FILENAME}" 2>/dev/null | grep -E "HTTP|Content-Length|Content-Range|Accept-Ranges"
echo ""
echo "───────────────────────────────────────────────────────"
echo ""

# Step 6: Test Range request - specific middle chunk
echo "🔹 Test 5: Range request - middle chunk 500KB-600KB (HTTP 206 expected)"
echo "   Request: GET /video-files/$FILENAME"
echo "   Headers: Range: bytes=512000-614399"
echo ""
curl -H "Range: bytes=512000-614399" -s -o /dev/null -D - "${BASE_URL}/video-files/${FILENAME}" 2>/dev/null | grep -E "HTTP|Content-Length|Content-Range|Accept-Ranges"
echo ""
echo "═══════════════════════════════════════════════════════"
echo ""
echo "✅ Test completed!"
echo ""
echo "Expected results:"
echo "  - Test 1: HTTP/1.1 200 OK"
echo "  - Test 2-5: HTTP/1.1 206 Partial Content"
echo "  - All tests: Accept-Ranges: bytes"
echo "  - Tests 2-5: Content-Range header present"
echo ""
