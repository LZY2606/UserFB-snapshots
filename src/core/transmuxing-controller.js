/*
 * Copyright (C) 2016 Bilibili. All Rights Reserved.
 *
 * @author zheng qian <xqq@xqq.im>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

import EventEmitter from 'events';
import Log from '../utils/logger.js';
import Browser from '../utils/browser.js';
import MediaInfo from './media-info.js';
import FLVDemuxer from '../demux/flv-demuxer.js';
import MP4Remuxer from '../remux/mp4-remuxer.js';
import DemuxErrors from '../demux/demux-errors.js';
import IOController from '../io/io-controller.js';
import TransmuxingEvents from './transmuxing-events.js';
import {planVerifiedSeek} from './verified-seek.js';
import {LoaderStatus, LoaderErrors} from '../io/loader.js';

// Transmuxing (IO, Demuxing, Remuxing) controller, with multipart support
class TransmuxingController {

    constructor(mediaDataSource, config) {
        this.TAG = 'TransmuxingController';
        this._emitter = new EventEmitter();

        this._config = config;

        // treat single part media as multipart media, which has only one segment
        if (!mediaDataSource.segments) {
            mediaDataSource.segments = [{
                duration: mediaDataSource.duration,
                filesize: mediaDataSource.filesize,
                url: mediaDataSource.url
            }];
        }

        // fill in default IO params if not exists
        if (typeof mediaDataSource.cors !== 'boolean') {
            mediaDataSource.cors = true;
        }
        if (typeof mediaDataSource.withCredentials !== 'boolean') {
            mediaDataSource.withCredentials = false;
        }

        this._mediaDataSource = mediaDataSource;
        this._currentSegmentIndex = 0;
        let totalDuration = 0;

        this._mediaDataSource.segments.forEach((segment) => {
            // timestampBase for each segment, and calculate total duration
            segment.timestampBase = totalDuration;
            totalDuration += segment.duration;
            // params needed by IOController
            segment.cors = mediaDataSource.cors;
            segment.withCredentials = mediaDataSource.withCredentials;
            // referrer policy control, if exist
            if (config.referrerPolicy) {
                segment.referrerPolicy = config.referrerPolicy;
            }
        });

        if (!isNaN(totalDuration) && this._mediaDataSource.duration !== totalDuration) {
            this._mediaDataSource.duration = totalDuration;
        }

        this._mediaInfo = null;
        this._demuxer = null;
        this._remuxer = null;
        this._ioctl = null;

        this._pendingSeekTime = null;
        this._pendingResolveSeekPoint = null;

        this._verifiedSeekReader = null;
        this._pendingVerifiedSeekTime = null;
        this._segmentKeyframes = [];  // full original AMF keyframes per segment, in program milliseconds
        this._seekEpoch = 0;  // invalidates stale async seek verification

        this._statisticsReporter = null;
    }

    destroy() {
        this._cancelVerifiedSeek();
        this._mediaInfo = null;
        this._mediaDataSource = null;

        if (this._statisticsReporter) {
            this._disableStatisticsReporter();
        }
        if (this._ioctl) {
            this._ioctl.destroy();
            this._ioctl = null;
        }
        if (this._demuxer) {
            this._demuxer.destroy();
            this._demuxer = null;
        }
        if (this._remuxer) {
            this._remuxer.destroy();
            this._remuxer = null;
        }

        this._emitter.removeAllListeners();
        this._emitter = null;
    }

    on(event, listener) {
        this._emitter.addListener(event, listener);
    }

    off(event, listener) {
        this._emitter.removeListener(event, listener);
    }

    start() {
        this._loadSegment(0);
        this._enableStatisticsReporter();
    }

    _loadSegment(segmentIndex, optionalFrom) {
        this._currentSegmentIndex = segmentIndex;
        let dataSource = this._mediaDataSource.segments[segmentIndex];

        let ioctl = this._ioctl = new IOController(dataSource, this._config, segmentIndex);
        ioctl.onError = this._onIOException.bind(this);
        ioctl.onSeeked = this._onIOSeeked.bind(this);
        ioctl.onComplete = this._onIOComplete.bind(this);
        ioctl.onRedirect = this._onIORedirect.bind(this);
        ioctl.onRecoveredEarlyEof = this._onIORecoveredEarlyEof.bind(this);

        if (optionalFrom) {
            this._demuxer.bindDataSource(this._ioctl);
        } else {
            ioctl.onDataArrival = this._onInitChunkArrival.bind(this);
        }

        ioctl.open(optionalFrom);
    }

    stop() {
        this._internalAbort();
        this._cancelVerifiedSeek();
        this._disableStatisticsReporter();
    }

    _internalAbort() {
        if (this._ioctl) {
            this._ioctl.destroy();
            this._ioctl = null;
        }
    }

    pause() {  // take a rest
        if (this._ioctl && this._ioctl.isWorking()) {
            this._ioctl.pause();
            this._disableStatisticsReporter();
        }
    }

    resume() {
        if (this._ioctl && this._ioctl.isPaused()) {
            this._ioctl.resume();
            this._enableStatisticsReporter();
        }
    }

    /**
     * Enable optional verified-seek: reader(segmentIndex, offset, size) returns
     * a Promise<Uint8Array> for a small file range. Without a reader the
     * original seek path is untouched.
     */
    setVerifiedSeekReader(reader) {
        if (typeof reader !== 'function') {
            this._verifiedSeekReader = null;
            return;
        }
        this._verifiedSeekReader = reader;
        // Data needed for a deferred verification may now be available.
        Promise.resolve().then(() => {
            this._retryDeferredVerifiedSeek();
        });
    }

    seek(milliseconds) {
        if (this._mediaInfo == null || !this._mediaInfo.isSeekable()) {
            return;
        }

        if (this._verifiedSeekReader != null) {
            this._seekVerified(milliseconds);
            return;
        }

        this._seekByTable(milliseconds);
    }

    // Original synchronous seek path, used when verified seek isn't enabled.
    _seekByTable(milliseconds) {
        let targetSegmentIndex = this._searchSegmentIndexContains(milliseconds);

        if (targetSegmentIndex === this._currentSegmentIndex) {
            // intra-segment seeking
            let segmentInfo = this._mediaInfo.segments[targetSegmentIndex];

            if (segmentInfo == undefined) {
                // current segment loading started, but mediainfo hasn't received yet
                // wait for the metadata loaded, then seek to expected position
                this._pendingSeekTime = milliseconds;
            } else {
                let keyframe = segmentInfo.getNearestKeyframe(milliseconds);
                this._remuxer.seek(keyframe.milliseconds);
                this._ioctl.seek(keyframe.fileposition);
                // Will be resolved in _onRemuxerMediaSegmentArrival()
                this._pendingResolveSeekPoint = keyframe.milliseconds;
            }
        } else {
            // cross-segment seeking
            let targetSegmentInfo = this._mediaInfo.segments[targetSegmentIndex];

            if (targetSegmentInfo == undefined) {
                // target segment hasn't been loaded. We need metadata then seek to expected time
                this._pendingSeekTime = milliseconds;
                this._internalAbort();
                this._remuxer.seek();
                this._remuxer.insertDiscontinuity();
                this._loadSegment(targetSegmentIndex);
                // Here we wait for the metadata loaded, then seek to expected position
            } else {
                // We have target segment's metadata, direct seek to target position
                let keyframe = targetSegmentInfo.getNearestKeyframe(milliseconds);
                this._internalAbort();
                this._remuxer.seek(milliseconds);
                this._remuxer.insertDiscontinuity();
                this._demuxer.resetMediaInfo();
                this._demuxer.timestampBase = this._mediaDataSource.segments[targetSegmentIndex].timestampBase;
                this._loadSegment(targetSegmentIndex, keyframe.fileposition);
                this._pendingResolveSeekPoint = keyframe.milliseconds;
                this._reportSegmentMediaInfo(targetSegmentIndex);
            }
        }

        this._enableStatisticsReporter();
    }

    _seekVerified(milliseconds) {
        this._pendingSeekTime = null;
        this._seekEpoch++;
        let epoch = this._seekEpoch;
        this._pendingVerifiedSeekTime = milliseconds;

        let targetSegmentIndex = this._searchSegmentIndexContains(milliseconds);

        if (targetSegmentIndex !== this._currentSegmentIndex &&
            this._segmentKeyframes[targetSegmentIndex] == null) {
            // Target segment metadata is unknown. Load it from the beginning
            // first, exactly like the original path; once its media info says
            // the keyframes table, the pending seek is retried with verification.
            this._pendingSeekTime = milliseconds;
            this._internalAbort();
            this._remuxer.seek();
            this._remuxer.insertDiscontinuity();
            this._loadSegment(targetSegmentIndex);
            this._enableStatisticsReporter();
            return;
        }

        // Verification needs the target segment's keyframes table and a known
        // file length. Without them keep current playback; once both arrive the
        // pending seek is retried.
        if (!this._canVerifySegment(targetSegmentIndex)) {
            return;
        }

        Promise.resolve().then(() => {
            if (epoch !== this._seekEpoch) {
                return;  // superseded by a newer seek / stop
            }
            this._verifyAndApplySeek(targetSegmentIndex, milliseconds, epoch);
        });

        this._enableStatisticsReporter();
    }

    _canVerifySegment(segmentIndex) {
        if (this._verifiedSeekReader == null) {
            return false;
        }
        return this._segmentKeyframes[segmentIndex] != null &&
               this._getSegmentFileSize(segmentIndex) != null;
    }

    _getSegmentFileSize(segmentIndex) {
        let segments = this._mediaDataSource.segments;
        let segment = segments[segmentIndex];
        if (segment == undefined) {
            return null;
        }
        if (typeof segment.filesize === 'number' && segment.filesize > 0) {
            return segment.filesize;
        }
        // filesize may be unknown until the loader learns the Content-Length
        if (segmentIndex === this._currentSegmentIndex && this._ioctl != null) {
            let totalLength = this._ioctl.totalLength;
            if (typeof totalLength === 'number' && totalLength > 0) {
                return totalLength;
            }
        }
        return null;
    }

    _retryDeferredVerifiedSeek() {
        if (this._pendingVerifiedSeekTime == null || this._verifiedSeekReader == null) {
            return;
        }
        let target = this._pendingVerifiedSeekTime;
        let targetSegmentIndex = this._searchSegmentIndexContains(target);
        // A retry is only useful once the needed data exists; calling
        // _seekVerified before that would re-trigger a from-0 segment load.
        if (!this._canVerifySegment(targetSegmentIndex)) {
            return;
        }
        this._pendingVerifiedSeekTime = null;
        this._seekVerified(target);
    }

    _cancelVerifiedSeek() {
        this._seekEpoch++;
        this._pendingVerifiedSeekTime = null;
        this._pendingSeekTime = null;
    }

    async _verifyAndApplySeek(targetSegmentIndex, milliseconds, epoch) {
        let reader = this._verifiedSeekReader;
        let segmentKeyframes = this._segmentKeyframes[targetSegmentIndex];
        let fileSize = this._getSegmentFileSize(targetSegmentIndex);
        let timestampBase = this._mediaDataSource.segments[targetSegmentIndex].timestampBase;

        if (reader == null || segmentKeyframes == null || fileSize == null) {
            return;
        }

        let table = {
            times: segmentKeyframes.times,
            filepositions: segmentKeyframes.filepositions
        };

        let readAt = function (offset, size) {
            return reader(targetSegmentIndex, offset, size);
        };

        let verified = null;
        try {
            verified = await planVerifiedSeek(table, milliseconds, fileSize, readAt, timestampBase);
        } catch (error) {
            // A failed range read leaves playback untouched.
            return;
        }

        if (epoch !== this._seekEpoch) {
            return;  // a newer seek or stop happened while reading
        }

        if (verified == null) {
            // No verified position: do not jump to the hinted address, and do
            // not reset what is currently playing.
            this._pendingVerifiedSeekTime = null;
            return;
        }

        this._pendingVerifiedSeekTime = null;
        this._applyVerifiedSeek(targetSegmentIndex, verified, milliseconds);
        this._enableStatisticsReporter();
    }

    _applyVerifiedSeek(targetSegmentIndex, keyframe, milliseconds) {
        if (targetSegmentIndex === this._currentSegmentIndex) {
            if (this._mediaInfo.segments[targetSegmentIndex] == undefined) {
                // metadata not ready yet, keep it pending
                this._pendingSeekTime = keyframe.milliseconds;
                return;
            }
            this._remuxer.seek(keyframe.milliseconds);
            this._ioctl.seek(keyframe.fileposition);
            this._pendingResolveSeekPoint = keyframe.milliseconds;
        } else {
            // Same structure as the original cross-segment path, but the file
            // position comes from verification.
            this._internalAbort();
            this._remuxer.seek(milliseconds);
            this._remuxer.insertDiscontinuity();
            this._demuxer.resetMediaInfo();
            this._demuxer.timestampBase = this._mediaDataSource.segments[targetSegmentIndex].timestampBase;
            this._loadSegment(targetSegmentIndex, keyframe.fileposition);
            this._pendingResolveSeekPoint = keyframe.milliseconds;
            this._reportSegmentMediaInfo(targetSegmentIndex);
        }
    }

    _searchSegmentIndexContains(milliseconds) {
        let segments = this._mediaDataSource.segments;
        let idx = segments.length - 1;

        for (let i = 0; i < segments.length; i++) {
            if (milliseconds < segments[i].timestampBase) {
                idx = i - 1;
                break;
            }
        }
        return idx;
    }

    _onInitChunkArrival(data, byteStart) {
        let probeData = null;
        let consumed = 0;

        if (byteStart > 0) {
            // IOController seeked immediately after opened, byteStart > 0 callback may received
            this._demuxer.bindDataSource(this._ioctl);
            this._demuxer.timestampBase = this._mediaDataSource.segments[this._currentSegmentIndex].timestampBase;

            consumed = this._demuxer.parseChunks(data, byteStart);
        } else if ((probeData = FLVDemuxer.probe(data)).match) {
            // Always create new FLVDemuxer
            this._demuxer = new FLVDemuxer(probeData, this._config);

            if (!this._remuxer) {
                this._remuxer = new MP4Remuxer(this._config);
            }

            let mds = this._mediaDataSource;
            if (mds.duration != undefined && !isNaN(mds.duration)) {
                this._demuxer.overridedDuration = mds.duration;
            }
            if (typeof mds.hasAudio === 'boolean') {
                this._demuxer.overridedHasAudio = mds.hasAudio;
            }
            if (typeof mds.hasVideo === 'boolean') {
                this._demuxer.overridedHasVideo = mds.hasVideo;
            }

            this._demuxer.timestampBase = mds.segments[this._currentSegmentIndex].timestampBase;

            this._demuxer.onError = this._onDemuxException.bind(this);
            this._demuxer.onMediaInfo = this._onMediaInfo.bind(this);
            this._demuxer.onMetaDataArrived = this._onMetaDataArrived.bind(this);
            this._demuxer.onScriptDataArrived = this._onScriptDataArrived.bind(this);

            this._remuxer.bindDataSource(this._demuxer
                         .bindDataSource(this._ioctl
            ));

            this._remuxer.onInitSegment = this._onRemuxerInitSegmentArrival.bind(this);
            this._remuxer.onMediaSegment = this._onRemuxerMediaSegmentArrival.bind(this);

            consumed = this._demuxer.parseChunks(data, byteStart);
        } else {
            probeData = null;
            Log.e(this.TAG, 'Non-FLV, Unsupported media type!');
            Promise.resolve().then(() => {
                this._internalAbort();
            });
            this._emitter.emit(TransmuxingEvents.DEMUX_ERROR, DemuxErrors.FORMAT_UNSUPPORTED, 'Non-FLV, Unsupported media type');

            consumed = 0;
        }

        return consumed;
    }

    _onMediaInfo(mediaInfo) {
        if (this._mediaInfo == null) {
            // Store first segment's mediainfo as global mediaInfo
            this._mediaInfo = Object.assign({}, mediaInfo);
            this._mediaInfo.keyframesIndex = null;
            this._mediaInfo.segments = [];
            this._mediaInfo.segmentCount = this._mediaDataSource.segments.length;
            Object.setPrototypeOf(this._mediaInfo, MediaInfo.prototype);
        }

        let segmentInfo = Object.assign({}, mediaInfo);
        Object.setPrototypeOf(segmentInfo, MediaInfo.prototype);
        this._mediaInfo.segments[this._currentSegmentIndex] = segmentInfo;

        this._captureSegmentKeyframes(this._currentSegmentIndex);

        // notify mediaInfo update
        this._reportSegmentMediaInfo(this._currentSegmentIndex);

        if (this._pendingSeekTime != null) {
            Promise.resolve().then(() => {
                let target = this._pendingSeekTime;
                this._pendingSeekTime = null;
                this.seek(target);
            });
        } else {
            this._retryDeferredVerifiedSeek();
        }
    }

    // Keep the original AMF keyframes table (including its first entry) for the
    // given segment, expressed in program milliseconds.
    _captureSegmentKeyframes(segmentIndex) {
        if (this._demuxer == null || this._demuxer.keyframesTable == null) {
            return;
        }
        let source = this._demuxer.keyframesTable;
        let timestampBase = this._mediaDataSource.segments[segmentIndex].timestampBase;
        let times = [];
        let filepositions = [];
        for (let i = 0; i < source.times.length; i++) {
            times.push(timestampBase + Math.floor(source.times[i] * 1000));
            filepositions.push(source.filepositions[i]);
        }
        this._segmentKeyframes[segmentIndex] = {
            times: times,
            filepositions: filepositions
        };
    }

    _onMetaDataArrived(metadata) {
        this._emitter.emit(TransmuxingEvents.METADATA_ARRIVED, metadata);
    }

    _onScriptDataArrived(data) {
        this._emitter.emit(TransmuxingEvents.SCRIPTDATA_ARRIVED, data);
    }

    _onIOSeeked() {
        this._remuxer.insertDiscontinuity();
    }

    _onIOComplete(extraData) {
        let segmentIndex = extraData;
        let nextSegmentIndex = segmentIndex + 1;

        if (nextSegmentIndex < this._mediaDataSource.segments.length) {
            this._internalAbort();
            this._remuxer.flushStashedSamples();
            this._loadSegment(nextSegmentIndex);
        } else {
            this._remuxer.flushStashedSamples();
            this._emitter.emit(TransmuxingEvents.LOADING_COMPLETE);
            this._disableStatisticsReporter();
        }
    }

    _onIORedirect(redirectedURL) {
        let segmentIndex = this._ioctl.extraData;
        this._mediaDataSource.segments[segmentIndex].redirectedURL = redirectedURL;
    }

    _onIORecoveredEarlyEof() {
        this._emitter.emit(TransmuxingEvents.RECOVERED_EARLY_EOF);
    }

    _onIOException(type, info) {
        Log.e(this.TAG, `IOException: type = ${type}, code = ${info.code}, msg = ${info.msg}`);
        this._emitter.emit(TransmuxingEvents.IO_ERROR, type, info);
        this._disableStatisticsReporter();
    }

    _onDemuxException(type, info) {
        Log.e(this.TAG, `DemuxException: type = ${type}, info = ${info}`);
        this._emitter.emit(TransmuxingEvents.DEMUX_ERROR, type, info);
    }

    _onRemuxerInitSegmentArrival(type, initSegment) {
        this._emitter.emit(TransmuxingEvents.INIT_SEGMENT, type, initSegment);
    }

    _onRemuxerMediaSegmentArrival(type, mediaSegment) {
        if (this._pendingSeekTime != null) {
            // Media segments after new-segment cross-seeking should be dropped.
            return;
        }
        this._emitter.emit(TransmuxingEvents.MEDIA_SEGMENT, type, mediaSegment);

        // Resolve pending seekPoint
        if (this._pendingResolveSeekPoint != null && type === 'video') {
            let syncPoints = mediaSegment.info.syncPoints;
            let seekpoint = this._pendingResolveSeekPoint;
            this._pendingResolveSeekPoint = null;

            // Safari: Pass PTS for recommend_seekpoint
            if (Browser.safari && syncPoints.length > 0 && syncPoints[0].originalDts === seekpoint) {
                seekpoint = syncPoints[0].pts;
            }
            // else: use original DTS (keyframe.milliseconds)

            this._emitter.emit(TransmuxingEvents.RECOMMEND_SEEKPOINT, seekpoint);
        }
    }

    _enableStatisticsReporter() {
        if (this._statisticsReporter == null) {
            this._statisticsReporter = self.setInterval(
                this._reportStatisticsInfo.bind(this),
            this._config.statisticsInfoReportInterval);
        }
    }

    _disableStatisticsReporter() {
        if (this._statisticsReporter) {
            self.clearInterval(this._statisticsReporter);
            this._statisticsReporter = null;
        }
    }

    _reportSegmentMediaInfo(segmentIndex) {
        let segmentInfo = this._mediaInfo.segments[segmentIndex];
        let exportInfo = Object.assign({}, segmentInfo);

        exportInfo.duration = this._mediaInfo.duration;
        exportInfo.segmentCount = this._mediaInfo.segmentCount;
        delete exportInfo.segments;
        delete exportInfo.keyframesIndex;

        this._emitter.emit(TransmuxingEvents.MEDIA_INFO, exportInfo);
    }

    _reportStatisticsInfo() {
        let info = {};

        info.url = this._ioctl.currentURL;
        info.hasRedirect = this._ioctl.hasRedirect;
        if (info.hasRedirect) {
            info.redirectedURL = this._ioctl.currentRedirectedURL;
        }

        info.speed = this._ioctl.currentSpeed;
        info.loaderType = this._ioctl.loaderType;
        info.currentSegmentIndex = this._currentSegmentIndex;
        info.totalSegmentCount = this._mediaDataSource.segments.length;

        this._emitter.emit(TransmuxingEvents.STATISTICS_INFO, info);
    }

}

export default TransmuxingController;