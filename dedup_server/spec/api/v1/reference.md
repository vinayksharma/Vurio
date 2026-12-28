# Vurio API, version 1

Generated from the definition by the unit test `ApiSpecTest`; do not edit.
Change the descriptions in the definition and run the test with `VURIO_UPDATE_SPEC=1`.

The API is gRPC. The definition is protocol buffers version 3, package `vurio.dedup`, published beside
this page as [dedup.proto](dedup.proto); a client in any language is generated from it.
This page covers every service. [README.md](README.md) says how to connect and how to tell
whether a call worked.

Text fields that carry structured content say what they follow:

- **JSON** fields conform to a definition in the pipeline schema,
  [pipeline.schema.json](../../pipeline/v1/pipeline.schema.json) (`urn:vurio:pipeline:v1`).
- **CEL** fields are conditions in the environment [vurio.pipeline.v1](../../pipeline/v1/environment.yaml).

So a pipeline file, a chain sent to the API and a condition typed into the app are checked against
one definition of their types.

## Services

### SecurityService

---------------------------------------------------------
Security / pairing handshake

Every gRPC call (except Handshake itself) must carry the per-instance session
token in the "x-vurio-token" metadata header. A client obtains that token by
presenting the server's startup cookie (read from a 0600 file only the same
OS user can open) to Handshake. This binds a client to one server instance.

BROKER-1: a UI then LOCKS the instance by holding the Session stream. While
one is held, Handshake refuses every other caller ("BUSY: ..."), and the
instance advertises itself as busy to the broker. When the stream ends —
the UI quit or died — the instance shuts down: a server is single-use.
---------------------------------------------------------

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `Handshake` | [HandshakeRequest](#handshakerequest) | [HandshakeResponse](#handshakeresponse) | Exchanges the server's startup cookie for the session token. The only call that needs no token; every other call without a valid one is closed with UNAUTHENTICATED. A refusal is reported in the reply (`ok` false, `error_message`), not as a status. The checks run in this order: the cookie, then the build (version and commit must equal the server's), then whether another client holds the Session stream. UNAVAILABLE: the server is about to start again on another catalogue; try again and pair with the new one. |
| `Session` | [SessionRequest](#sessionrequest) | stream of [SessionEvent](#sessionevent) | Requires the session token. The server writes a SessionEvent about once a second for as long as the pairing stands; a second concurrent caller is refused with ALREADY_EXISTS. |

### ConfigService

The server's settings: named values of four kinds (true or false, whole
number, number, text), each with a description. A change is kept in the
server's configuration file and takes effect in the parts of the server
that watch that setting.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `GetConfig` | [GetConfigRequest](#getconfigrequest) | [GetConfigResponse](#getconfigresponse) | Every setting with its value and descriptions, as one JSON text. The request's `key` is not read: the reply always holds all of them. |
| `UpdateConfig` | [UpdateConfigRequest](#updateconfigrequest) | [UpdateConfigResponse](#updateconfigresponse) | Sets one setting and saves the configuration. A refusal is reported in the reply (`success` false, `error_message`), not as a status: the key is not a setting, the text cannot be read as the setting's kind, or the setting's own check turned the value down. Nothing is saved then. |

### MediaLocationsService

Media locations: the folders the catalogue scans for photographs and
videos.

A location is named by its path as it was registered. Paths are matched
without regard to case, to "\" against "/" or to a trailing slash. The
calls here answer OK and report a refusal in `success` and
`error_message`; no call moves or deletes a photograph, except that
DeregisterLocation puts ejected files back.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `RegisterLocation` | [RegisterLocationRequest](#registerlocationrequest) | [RegisterLocationResponse](#registerlocationresponse) | Registers a folder as a media location and starts scanning it. Registering a folder that is already registered scans it again. The folder is not required to exist: a location on a drive that is not connected can be registered.  `success` false: the path is empty, the registration could not be stored, or the edits folder is in use by another location (nothing is registered then). When the location was registered but its edits folder could not be set, `success` is true and `error_message` says why. |
| `DeregisterLocation` | [DeregisterLocationRequest](#deregisterlocationrequest) | [DeregisterLocationResponse](#deregisterlocationresponse) | Removes a media location: the catalogue forgets its files, their duplicate groups, cached images and edits. The photographs stay on disk. Files that were ejected from the location are moved back to where they were first; one whose original place now holds another file stays in its eject folder, on disk, and nothing is replaced. Work waiting in the server's queues is dropped and a running scan is stopped.  The call can be repeated: a path that is not registered answers `success` true and changes nothing. `success` false: the location is the open catalogue's own imports or linked folder (nothing is changed), or the registration could not be removed. |
| `ChangePath` | [ChangePathRequest](#changepathrequest) | [ChangePathResponse](#changepathresponse) | Tells the catalogue that a location's folder is now at another path, after the user moved it or a drive came back under another name. Nothing is moved on disk: the stored path of every file of the location is rewritten.  Before anything changes the server looks for up to 20 of the location's files under `new_path`, by relative path and byte size, and refuses unless at least 80% are there. `success` false also when a path is empty, `old_path` is not a location, `new_path` is not an existing folder, or the location has no files.  When only some files could be rewritten `success` is false, `files_updated` is above 0, and both paths stay registered so the call can be repeated. |
| `GetStatus` | [GetStatusRequest](#getstatusrequest) | [GetStatusResponse](#getstatusresponse) | The registered locations and the counts behind the status bar: files scanned, processed and failed, duplicate finding, face scanning, worker threads. Cheap enough to poll; the app asks every 2 seconds. Never refuses: a count the server cannot read is 0. |
| `LocateMissingFile` | [LocateMissingFileRequest](#locatemissingfilerequest) | [LocateMissingFileResponse](#locatemissingfileresponse) | Relinks a disconnected location from one file the user found. `located_path` must be the same file as `member_path`: same byte size and same path below the location's root. The server takes the new root from it and then does what ChangePath does, with the same check of a sample of files.  `success` is true when at least one file was relinked; `error_message` may still name files that were not. `success` false: a path is empty, `member_path` is not in the catalogue, `located_path` is not a file, the size or sub-path differs, or ChangePath refused. |

### DuplicatesService

The photographs of the open catalogue as the app lists them: by capture
day, with search and the people filter, and by duplicate group. Also
ejecting (moving a file aside into its location's eject folder) and
restoring, folding old ejects into one tile a day, and the people the face
scan has grouped.
A call answers INTERNAL "Database missing" when no catalogue is open.
Calls that move files or change people answer OK and report a refusal in
the reply's success flag and error_message.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `GetDuplicateGroups` | [GetGroupsRequest](#getgroupsrequest) | [GetGroupsResponse](#getgroupsresponse) | One page of the duplicate groups, each with all its members. Groups are ordered by their representative's date, newest first, then by id, highest first. A group with fewer than two members is left out of the reply but still counted in the offset and in total_groups, so a page can hold fewer groups than `limit`. |
| `GetDayGroups` | [GetDayGroupsRequest](#getdaygroupsrequest) | [GetDayGroupsResponse](#getdaygroupsresponse) | One page of the day view: the photographs grouped by capture day, newest day first. Videos, ignored files and files that failed processing are left out. The capture time is the EXIF date and time, else the file's modification time, else the time it was scanned. Without a search, a duplicate group is shown whole on its representative's day: the other members sit beside it whatever their own day. With `search_query` or `filter_cluster_id` set, only the matches are listed, each on its own day. UNIMPLEMENTED: a query was given and text search is not available. UNAVAILABLE: the search failed (the message says why), or the catalogue was busy; the client keeps what it has and asks again. |
| `ListFaceClusters` | [ListFaceClustersRequest](#listfaceclustersrequest) | [ListFaceClustersResponse](#listfaceclustersresponse) | The face clusters (people) the face scan has made, largest first. |
| `NameFaceCluster` | [NameFaceClusterRequest](#namefaceclusterrequest) | [FaceClusterActionResponse](#faceclusteractionresponse) | Names a cluster as a person, or clears its name, and replaces that person's other names. A name is matched without regard to case. When another cluster already carries the name, all clusters of that person are merged into the largest one, and faces that fit the merged cluster badly are set loose again (purged_faces). A person left with no cluster is deleted. Refused with success false and "Failed to name cluster". |
| `MergeFaceClusters` | [MergeFaceClustersRequest](#mergefaceclustersrequest) | [FaceClusterActionResponse](#faceclusteractionresponse) | Moves the faces of the source clusters into the target and deletes the sources. The target keeps its name, or takes the first named source's when it has none. A pinned cover is kept; the target's wins when both are pinned. Faces that fit the merged cluster badly are set loose again (purged_faces). Refused with success false and "Failed to merge clusters" when the target does not exist or none of the sources does. |
| `SetFaceClusterHidden` | [SetFaceClusterHiddenRequest](#setfaceclusterhiddenrequest) | [FaceClusterActionResponse](#faceclusteractionresponse) | Hides a cluster from the list of people, or shows it again. Its faces and name are kept. An id that names no cluster changes nothing and is not reported. |
| `ListClusterFaces` | [ListClusterFacesRequest](#listclusterfacesrequest) | [ListClusterFacesResponse](#listclusterfacesresponse) | One page of a cluster's faces, best quality first, each with how well it fits the cluster. |
| `RemoveFaceFromCluster` | [RemoveFaceFromClusterRequest](#removefacefromclusterrequest) | [FaceClusterActionResponse](#faceclusteractionresponse) | Takes one face out of its cluster ("not this person"). The server remembers that the face does not belong there, so grouping never puts it back, also after a merge. The face scan may place it in another cluster later. A cluster left with no face is deleted. Refused with success false and "Failed to remove face" when the face does not exist or is in no cluster. |
| `SetFaceClusterCover` | [SetFaceClusterCoverRequest](#setfaceclustercoverrequest) | [FaceClusterActionResponse](#faceclusteractionresponse) | Pins one face as the cluster's cover. A pinned cover is no longer replaced by a better face; the pin ends only when that face leaves the cluster. Refused with success false and "face is not in this cluster". |
| `DissolveFaceCluster` | [DissolveFaceClusterRequest](#dissolvefaceclusterrequest) | [FaceClusterActionResponse](#faceclusteractionresponse) | Deletes a cluster and sets its faces loose, so the face scan groups them again under the current rules. The person and their other names are deleted when this was their only cluster. What "not this person" recorded against the cluster is forgotten. Refused with success false and "Failed to dissolve cluster" when the cluster does not exist. |
| `GetDayFiles` | [GetDayFilesRequest](#getdayfilesrequest) | [GetDayFilesResponse](#getdayfilesresponse) | More photographs of one day of the day view, in the order GetDayGroups lists them. Send the same search fields the day list was fetched with. A day with no photographs answers an empty list. INVALID_ARGUMENT: `day` is empty. UNIMPLEMENTED and UNAVAILABLE: as GetDayGroups. |
| `EjectDuplicates` | [EjectDuplicatesRequest](#ejectduplicatesrequest) | [EjectDuplicatesResponse](#ejectduplicatesresponse) | Ejects files: moves each into the eject folder of its location and points the catalogue at the new place. Any file of the catalogue can be ejected, not only a duplicate. The eject folder is a folder "ejected_<uuid>" in the location, made at the location's first eject. A file whose name is taken there goes into a sub-folder "<name>_<n>". Each eject is written to the audit trail. The catalogue is updated once, after all the moves. If that fails every move is taken back and every file counts as failed. A file already in an eject folder counts as a success. A file on a disconnected volume is skipped. Always answers OK; the reply carries the counts. |
| `UndoEjectDuplicates` | [UndoEjectDuplicatesRequest](#undoejectduplicatesrequest) | [UndoEjectDuplicatesResponse](#undoejectduplicatesresponse) | Restores ejected files: moves each back to the place it was ejected from and points the catalogue at it again. Each restore is written to the audit trail. An eject folder left empty is removed. A file is skipped when the volume of its eject folder or of its original place is disconnected. An ejected file that is gone from the disk counts as failed and its eject record is dropped. A restore never replaces a file: when something is already at the original place the ejected file stays where it is, with its record, and counts as failed. Always answers OK; the reply carries the counts. |
| `RestoreDayEjected` | [RestoreDayEjectedRequest](#restoredayejectedrequest) | [UndoEjectDuplicatesResponse](#undoejectduplicatesresponse) | Restores every folded ejected photograph of one day of the day view, as UndoEjectDuplicates does. Ejected photographs of the day that are still shown on their own are left alone. A day with nothing folded answers success with all counts 0. INVALID_ARGUMENT: `day` is empty. |
| `SetDayEjectFold` | [SetDayEjectFoldRequest](#setdayejectfoldrequest) | [SetDayEjectFoldResponse](#setdayejectfoldresponse) | Folds every ejected photograph of one day into the day's tile, or unfolds them so each is shown on its own again. Moves no file and is not written to the audit trail. INVALID_ARGUMENT: `day` is empty. INTERNAL: the change could not be saved. |
| `GetEjectSettings` | [Empty](#empty) | [EjectSettings](#ejectsettings) | When an ejected photograph stops being shown on its own. Until something is stored: folding on, after 24 hours. |
| `SetEjectSettings` | [EjectSettings](#ejectsettings) | [EjectSettings](#ejectsettings) | Stores the eject settings in the catalogue and answers what was stored. INVALID_ARGUMENT: fold_after_hours is below 0 or above 87600 (ten years). INTERNAL: the settings could not be saved. |
| `GetEligibleDuplicatePaths` | [GetEligibleDuplicatePathsRequest](#geteligibleduplicatepathsrequest) | [DuplicatePathsResponse](#duplicatepathsresponse) | The paths an "eject all duplicates" would take: every member of a group of two or more that is not the representative, is not ejected yet and is within `tightness` of the representative. Only paths are returned, so the client can eject them in chunks. A catalogue that cannot be read answers an empty list. |
| `GetEjectedDuplicatePaths` | [Empty](#empty) | [DuplicatePathsResponse](#duplicatepathsresponse) | The paths a "restore all duplicates" would take: every member of a group of two or more, representatives included, that lies in an eject folder. Files ejected for another reason (failed or ignored files) are not listed. |
| `SubscribeToDuplicateUpdates` | [Empty](#empty) | stream of [DuplicateGroupUpdate](#duplicategroupupdate) | A stream that tells the client the duplicate groups changed. Nothing is sent when the stream opens. One RELOAD is sent each time the duplicate finder has rebuilt the groups; a RELOAD is not queued behind one the client has not read yet. The stream stays open until the client cancels it. The server sends RELOAD only: ADDED, UPDATED and DELETED are never sent. |
| `GetGroupIndex` | [GetGroupIndexRequest](#getgroupindexrequest) | [GetGroupIndexResponse](#getgroupindexresponse) | The row of one group in the order GetDuplicateGroups lists them, so a client can find a group again after a RELOAD moved the rows. |

### AdvancedSettingsService

Maintenance of the open catalogue and a few settings: retrying and
ejecting files that failed or were set aside, forgetting what was ejected,
starting duplicate finding or face grouping over, pausing background work,
the integrity check, clearing caches, and reading the audit trail.
No call here deletes a photograph. An eject moves files into a folder
inside their own location; every other action changes only the catalogue's
records or files the server made itself (thumbnails, previews, renders).
The actions answer OK and report failure in the reply: `success` is false
and `error_message` says why. Only ListAuditEvents refuses with a gRPC
status.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `ResetErrors` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Marks every file whose processing failed as not yet processed, so the next scan tries it again. Files that are only waiting (queued, or held back while the server is busy) are left as they are. Nothing is moved or deleted. `success` is false when the catalogue could not be written. The counts are not filled. |
| `EjectErrors` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Moves every file whose processing failed out of the library, into a folder named `errored_<uuid>` at the top of the file's own location. The folder is made on first use and reused after that. A file is copied, the copy is compared with the original (SHA-1), the catalogue is updated to the new path, and only then is the original removed: a file is never lost half way. A file of the same name already in the folder is not overwritten; the new one goes into a subfolder `<name>_1`, `<name>_2`, ... Each file moved leaves an `eject` row in the audit trail with `category` "errored". UndoEjectErrors puts the files back. The files taken are those ResetErrors would retry: a file that is only queued or held back has not failed and stays. `success_count` and `failure_count` count files. A file fails when its location is not registered, the file is not on disk, or the copy did not match. |
| `UndoEjectErrors` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Moves every file that EjectErrors moved back to the path it came from, verified the same way, and marks it as not yet processed with its recorded errors cleared, so it is tried again. A restore never replaces a file: when something is already at the original path the ejected file stays in the eject folder, with its record, and counts as a failure. The eject folder is removed once it is empty. Each file restored leaves a `restore` row in the audit trail. A file no longer in the eject folder counts as a failure and its eject record is dropped. A file whose drive is not connected is counted in `skipped_unavailable` and keeps its record. |
| `EjectIgnored` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Moves every file the server set aside as not worth processing (an ignored file) out of the library, into a folder named `ignored_<uuid>` at the top of the file's own location. Works as EjectErrors does, with `category` "ignored" in the audit trail. UndoEjectIgnored puts the files back. |
| `UndoEjectIgnored` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Moves every file that EjectIgnored moved back to the path it came from and marks it as not yet processed, so it is looked at again. Works as UndoEjectErrors does, but recorded errors are kept. |
| `PurgeEjectedAndErrored` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Forgets every ejected file: those ejected by hand as duplicates and those ejected as errored or ignored. Their records leave the catalogue (the file's row, its duplicate memberships, errors, thumbnails and the record of the eject); a duplicate group that loses its representative gets the next best one. The files themselves stay in the eject folders and are not deleted. Not reversible: a purged file can no longer be restored by an undo call. Each file leaves a `purge` row in the audit trail. `success_count` and `failure_count` count files. |
| `ResetDuplicates` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Starts duplicate finding over: deletes every duplicate group and its members and marks every file as not yet compared. The finder builds the groups again in the background. No file is touched. `success` is false when the catalogue could not be written. The counts are not filled. |
| `ClearAllFaceGroups` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | FACE-8b: wipe the people layer — every cluster, person, alias, cannot-link, exemplar and pin. Detected faces and embeddings stay; the sweep regroups from scratch (fresh unnamed clusters within ticks). |
| `PauseProcessing` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Pauses background work: scheduled jobs stop, the worker pool starts no background task, and a scan or duplicate search that is running is abandoned. Work a user is waiting on is not paused: a thumbnail, viewer preview or full size render a client asks for (not marked background) is still made, and editing, previews of an edit and export run as usual. Stays paused until ResumeProcessing or a restart of the server. Calling it while paused changes nothing. `success` is false only when the server has no scheduler. |
| `ResumeProcessing` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Lets background work run again after PauseProcessing. Calling it when nothing is paused changes nothing. An integrity check pauses and resumes on its own; resuming while one runs lets other work write to the catalogue under it. `success` is false only when the server has no scheduler. |
| `StartDatabaseIntegrityCheck` | [Empty](#empty) | [AdvancedActionResponse](#advancedactionresponse) | Starts the integrity check in the background and returns at once; follow it with GetDatabaseIntegrityCheckStatus. Only one runs at a time: a second call answers `success` false with a message. The check pauses background work, then removes from the catalogue the records of every file that is no longer on disk, duplicate groups left with one member or none, and thumbnails, analysis results, errors and edit records that belong to no file. It compacts the database, resumes background work, then re-reads the metadata of RAW files and resolves place names. It never deletes a photograph or an edit's sidecar file; the only files it deletes are orphaned thumbnails. A file whose drive is not connected, or whose location's folder cannot be read, is left alone and counted in `files_unreachable`: nothing is known about it. |
| `GetDatabaseIntegrityCheckStatus` | [Empty](#empty) | [IntegrityCheckStatusResponse](#integritycheckstatusresponse) | Where the integrity check is and what it has removed so far. After a check the last one's numbers stay until the next starts. All zero with an empty phase when none has run since the server started. |
| `ClearAllCaches` | [Empty](#empty) | [ClearCachesResponse](#clearcachesresponse) | Deletes everything the server can make again: every thumbnail and preview file with their records, the viewer's full-resolution renders, generated masks, and the memory of files whose thumbnail or preview failed to generate, so they are tried again. Photographs, edits and the catalogue's other records are untouched. Thumbnails and previews are made again when next asked for. |
| `ConfigurePurityOrder` | [ConfigurePurityOrderRequest](#configurepurityorderrequest) | [AdvancedActionResponse](#advancedactionresponse) | Sets the order of the tests that choose a duplicate group's representative (the file to keep) and saves it in the configuration. The duplicate finder then regroups with the new order. The text is not checked here: see `purity_order` for how it is read. `success` is false only when the server has no configuration. |
| `GetUserTheme` | [Empty](#empty) | [GetUserThemeResponse](#getuserthemeresponse) | The colour theme stored for the app's windows. "os" (follow the system) when none was stored. The theme belongs to the app, not to one catalogue. |
| `SetUserTheme` | [SetUserThemeRequest](#setuserthemerequest) | [AdvancedActionResponse](#advancedactionresponse) | Stores the colour theme. Any text is taken; the server does not check it. `success` is false only when the server has no database to store it in; no message is given. |
| `ListAuditEvents` | [ListAuditEventsRequest](#listauditeventsrequest) | [ListAuditEventsResponse](#listauditeventsresponse) | AUDIT-1: reads the audit trail, newest first, a page at a time. There are two trails: the open catalogue's own (ejects, restores, purges, exports, edits, photographs added, locations, recipes) and the app's (what was done to a catalogue as a whole), which outlives a catalogue. Rows are only ever added; nothing here changes or removes one. INVALID_ARGUMENT: `limit` is negative or above 500, or `before_id` is negative. The app's trail on a server that has no app database is an empty reply, not an error. |

### MediaService

Images of a photograph for display: thumbnails, a screen-sized preview and
the full size.

No call returns pixels. An answer is the path of a JPEG file on the
server's disk, in its cache or the original itself; the client reads the
file, so it must see the same file system as the server.

An image that is not made yet is made in the background. The call answers
UNAVAILABLE at once, and a MediaReadyEvent tells when to ask again. A
photograph is named by `file_path`, its absolute path in the library. An
image already cached is served even while the photograph's drive is
disconnected.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `GetThumbnail` | [GetMediaRequest](#getmediarequest) | [MediaPathResponse](#mediapathresponse) | A small JPEG of the photograph with its saved edits applied, at the photograph's current revision. `size` is rounded to the nearest of 128, 256, 512 and 1024 pixels on the longer edge; the smallest cached thumbnail of at least that size is served, so the file may be larger than asked for.  UNAVAILABLE "Thumbnail generating": it is being made; wait for the event "thumbnail" of that file and size, then ask again. UNAVAILABLE "Thumbnail cache lookup busy": ask again, nothing was started. FAILED_PRECONDITION: the file failed three times in a row and is not tried again; the message is the reason. |
| `GetPreview` | [GetMediaRequest](#getmediarequest) | [MediaPathResponse](#mediapathresponse) | The image the viewer shows.  With `size` "full": a JPEG at the photograph's own resolution, rendered at the revision asked for in `render_revision` (0: the original without edits; a RAW file is developed). ABORTED "Revision superseded": that revision is not the photograph's current one and was not asked for earlier. UNAVAILABLE "Full resolution generating": wait for the event "preview_full".  With any other `size`: the photograph without its edits. A file that is not RAW and not above the size limit (5 MB unless configured) is answered with its own path. Otherwise a JPEG of at most 2560 pixels on the longer edge is served; UNAVAILABLE "Preview generating": wait for the event "preview".  FAILED_PRECONDITION: as for GetThumbnail. |
| `CancelMediaGeneration` | [CancelMediaRequest](#cancelmediarequest) | [Empty](#empty) | Drops an image that is waiting to be made because nobody needs it any more. A preview that is already being made is stopped as well; a thumbnail or a full size that is being made is finished and cached. Always answers OK, also when there was nothing to drop. No event is sent for a dropped image. |
| `SubscribeToMediaReady` | [Empty](#empty) | stream of [MediaReadyEvent](#mediareadyevent) | Events about the photographs, for as long as the client keeps the stream open: an image asked for with GetThumbnail or GetPreview was made or could not be, a photograph's edits changed, a mask or an export finished, a volume was connected or removed. `media_type` says which.  Every subscriber gets every event sent after it subscribed; nothing earlier is replayed. Thumbnails made by the scan are announced too. A subscriber that falls more than 1024 events behind loses the oldest. The server never ends the stream itself. |

### AdjustmentsService

Non-destructive edits to one photograph.

An edit is a document: a chain of tools with their settings, and the
photograph's undo history. It crosses the API as JSON text, the same
text its sidecar file holds, so adding a tool never changes this file.
The limits and defaults of every tool come from DescribeTools: a client
builds its controls from them and hard-codes no range.

A photograph is named by `file_path`, its absolute path in the library.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `DescribeTools` | [Empty](#empty) | [ToolDescriptors](#tooldescriptors) | The tools, mask sources and blend modes this server offers. |
| `GetAdjustments` | [AdjustmentsFileRequest](#adjustmentsfilerequest) | [AdjustmentDocumentResponse](#adjustmentdocumentresponse) | The photograph's saved edit and its history. |
| `SetAdjustments` | [SetAdjustmentsRequest](#setadjustmentsrequest) | [SetAdjustmentsResponse](#setadjustmentsresponse) | Checks and saves an edit, writes its sidecar file (or queues it while the folder is unreachable), discards the photograph's cached renders and sends a MediaReadyEvent "adjustments". INVALID_ARGUMENT carries the refusing tool's message; NOT_FOUND: the file is not in the library. |
| `GetEditsRoot` | [EditsRootRequest](#editsrootrequest) | [EditsRootResponse](#editsrootresponse) | The folder a media location's sidecar files are kept in. By default it is the location itself. |
| `SetEditsRoot` | [SetEditsRootRequest](#seteditsrootrequest) | [SetEditsRootResponse](#seteditsrootresponse) | Changes that folder and moves the existing sidecars into it. Refused when another location uses the folder, or when one lies inside the other. |
| `StepHistory` | [StepHistoryRequest](#stephistoryrequest) | [AdjustmentDocumentResponse](#adjustmentdocumentresponse) | Moves through the photograph's undo history. The chain of the step moved to is saved like any edit, without adding a step, and the resulting document is returned. OUT_OF_RANGE: there is no such step. |
| `SnapshotHistory` | [SnapshotRequest](#snapshotrequest) | [AdjustmentDocumentResponse](#adjustmentdocumentresponse) | Saves, restores, renames or deletes a named snapshot of the chain, kept beside the undo history. |
| `MaskStatus` | [Empty](#empty) | [MaskStatusResponse](#maskstatusresponse) | The state of the detected-mask sources: backends, models and cache. |
| `ClearMaskCache` | [Empty](#empty) | [MaskStatusResponse](#maskstatusresponse) | Deletes the cached detected masks and returns the state afterwards. |
| `LensProfile` | [LensProfileRequest](#lensprofilerequest) | [LensProfileResponse](#lensprofileresponse) | Looks up the lens profile for a photograph and returns the settings of the `lens` tool that correct it. Nothing is saved: the client puts the settings on a `lens` step. The camera, lens, focal length and aperture are the ones the catalogue read from the file. NOT_FOUND: the file is not in the library. |
| `ExportRendered` | [ExportRequest](#exportrequest) | [ExportResponse](#exportresponse) | Renders the saved chain at full resolution and writes a NEW file into `folder`. The source is never touched and an existing name is never reused (" (2)", " (3)" are appended). The new file gets no sidecar and is not added to the library by this call. INVALID_ARGUMENT: format, quality or folder; NOT_FOUND: the file is not in the library or is missing; PERMISSION_DENIED: the folder is not writable; INTERNAL: decoding or encoding failed. A MediaReadyEvent "export" follows every attempt. |
| `GetExportSettings` | [ExportSettingsRequest](#exportsettingsrequest) | [ExportSettingsResponse](#exportsettingsresponse) | EXPORT-1: what an export does, as the user last set it. Kept in the catalogue's database, so it belongs to the catalogue and not to the computer's app preferences. `stored` is false until the first SetExportSettings; the settings are then the defaults. |
| `SetExportSettings` | [SetExportSettingsRequest](#setexportsettingsrequest) | [ExportSettingsResponse](#exportsettingsresponse) | Replaces the stored settings with these. INVALID_ARGUMENT: quality outside 0..100, a negative size or resolution, or denoise outside [0, 1]. |

### RecipesService

Recipes: named chains that can be applied to any photograph.

A recipe is checked when it is saved, imported and applied. Recipes are
exchanged as pipeline files (spec/pipeline/v1). The client reads and
writes those files: the server takes and returns their text and stays
out of the user's folders.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `ListRecipes` | [Empty](#empty) | [RecipeList](#recipelist) | Every stored recipe, by name, archived ones included. |
| `SaveRecipe` | [SaveRecipeRequest](#savereciperequest) | [RecipeResponse](#reciperesponse) | Saves a chain as a new recipe. INVALID_ARGUMENT: the chain was refused (the message names the step); ALREADY_EXISTS: the name is taken; NOT_FOUND: `from_file_path` has no edit. |
| `UpdateRecipe` | [UpdateRecipeRequest](#updatereciperequest) | [RecipeResponse](#reciperesponse) | Renames a recipe, changes its description or replaces its chain. |
| `DeleteRecipe` | [RecipeIdRequest](#recipeidrequest) | [Empty](#empty) | Deletes a recipe. A deleted starter recipe is not offered again. |
| `SetRecipeArchived` | [SetRecipeArchivedRequest](#setrecipearchivedrequest) | [RecipeResponse](#reciperesponse) | Archives or restores a recipe. An archived recipe stays stored and keeps its name, but clients leave it out of the list they offer. |
| `ValidateChain` | [ValidateChainRequest](#validatechainrequest) | [ValidateChainResponse](#validatechainresponse) | Checks a chain without saving anything; against a photograph when `file_path` is set. |
| `ApplyRecipe` | [ApplyRecipeRequest](#applyreciperequest) | [SetAdjustmentsResponse](#setadjustmentsresponse) | Applies a recipe to a photograph and saves the result as one history step. Conditions are answered and driven values written for that photograph first. |
| `AutoEnhance` | [AdjustmentsFileRequest](#adjustmentsfilerequest) | [SetAdjustmentsResponse](#setadjustmentsresponse) | Reads the photograph (its tones, haze, noise, its sky, skin and subject, the kind of scene) and saves the tools that correct what it finds, as one group named "Auto" (spec/pipeline/v1/auto.md). The group goes at the front of the chain, behind any geometry and under everything else: Auto corrects the photograph itself, not the look on it. One that is already there is replaced. The group has one parameter, "auto" (SetChainParameters): 0 is the photograph as it was, 1 what Auto worked out, up to 1.5 half as much again. Each step carries a "note" with the reading that called for it, and the group's first step "saw", the readings as lines of text. Lens corrections (when the lens is known) and a straighten with its crop (when the chain has no geometry and a tilted horizon was found) go in front as steps of their own, marked "auto"; the next Auto replaces those the user has not changed. A RAW file is developed first. INVALID_ARGUMENT: the photograph needs nothing. NOT_FOUND: the photograph could not be read. |
| `CheckCondition` | [CheckConditionRequest](#checkconditionrequest) | [CheckConditionResponse](#checkconditionresponse) | Checks a condition and, when a file is given, answers it for that photograph. Also lists what a condition can read, with the photograph's values. An empty expression is not checked: the reply carries the list alone. |
| `ExportRecipes` | [RecipeIdsRequest](#recipeidsrequest) | [RecipesFile](#recipesfile) | The text of a pipeline file holding the named recipes. |
| `ImportRecipes` | [ImportRecipesRequest](#importrecipesrequest) | [ImportRecipesResult](#importrecipesresult) | Stores the recipes in a pipeline file's text and reports what became of each. |
| `ListLuts` | [Empty](#empty) | [LutList](#lutlist) | The 3D colour tables a LUT step can name (`params.lut` of the `lut` tool), by name. They are kept with the recipes and belong to the app, not to one catalogue. |
| `AddLut` | [AddLutRequest](#addlutrequest) | [LutResponse](#lutresponse) | Reads the text of a 3D `.cube` file and keeps the table. A table with the same numbers as one already kept is not stored twice: the reply is the one that is there, under the name it has. |
| `RemoveLut` | [LutIdRequest](#lutidrequest) | [LutResponse](#lutresponse) | Forgets a table. A step that names it then changes nothing. |
| `GetSceneSignals` | [SceneSignalsRequest](#scenesignalsrequest) | [SceneSignalsResponse](#scenesignalsresponse) | The scene signals a value may follow, with the photograph's readings. An empty `file_path` returns the list without readings. |
| `ResolveDrivers` | [ResolveDriversRequest](#resolvedriversrequest) | [ResolveDriversResponse](#resolvedriversresponse) | Makes a chain that comes from another photograph this photograph's: every value that follows a signal is written for it, and every step and branch with a condition is switched on or off by the condition's answer. Nothing is saved. |
| `SetChainParameters` | [SetChainParametersRequest](#setchainparametersrequest) | [SetChainParametersResponse](#setchainparametersresponse) | CAP-1b: moves the knobs of one applied recipe. The values are written into the drivers that follow those parameters and the values the drivers give are written into their steps; a step or branch of that recipe whose condition reads a parameter is switched on or off by the condition's new answer; nothing else in the chain changes and nothing is saved. The answer also lists the recipe's parameters as they now stand; with no `values` it only lists them. |

### PreviewService

The live preview of an edit in progress.

Every frame is rendered by the server from the photograph's decoded
working-size picture, through the document the client is editing,
saved or not. A client keeps one request in flight and sends its newest
document when the previous frame returns.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `RenderPreview` | [RenderPreviewRequest](#renderpreviewrequest) | [PreviewFrame](#previewframe) | Renders one frame. INVALID_ARGUMENT: the document was refused; NOT_FOUND: the file is not in the library. |
| `ReleasePreview` | [AdjustmentsFileRequest](#adjustmentsfilerequest) | [Empty](#empty) | Drops the photograph's render session (the decoded picture and the cached steps) now. Sessions also expire on their own. |
| `PickParams` | [PickParamsRequest](#pickparamsrequest) | [PickParamsResponse](#pickparamsresponse) | The eyedropper: the values a step should take for a point picked on the picture. The server reads the colour ENTERING that step at the point, and the step's tool works out the values. INVALID_ARGUMENT carries the reason (no such step, the tool has no eyedropper, the spot is too dark, clipped or outside the picture); NOT_FOUND: the file is not in the library. |

### CatalogueService

---------------------------------------------------------
Catalogue Service
---------------------------------------------------------
A catalogue is one folder holding a library's database, its caches and
the photos imported into it. A server runs on exactly one; an action
that changes which, or that needs the open catalogue's database closed,
answers with `restarting` and the server then starts again on its own.
The client waits for it the way it waits for a server at launch.

| Call | Takes | Returns | What it does |
|---|---|---|---|
| `ListCatalogues` | [Empty](#empty) | [CatalogueList](#cataloguelist) | Every catalogue the app knows, the most recently opened first, and the folder a new one goes into by default. Each one's folder is checked as the list is made (`available`). |
| `GetCurrentCatalogue` | [Empty](#empty) | [CurrentCatalogue](#currentcatalogue) | The catalogue this server runs on, or the one it could not open and why. Also carries the notice about an action that failed during the last restart; the notice is the same on every call until the server starts again. |
| `CreateCatalogue` | [CreateCatalogueRequest](#createcataloguerequest) | [CatalogueActionResponse](#catalogueactionresponse) | Makes a new, empty catalogue at <parent>/<name> and adds it to the list. It is not opened: call OpenCatalogue for that, so `restarting` is never set here. An existing folder is taken when it is empty or holds only the photos a deleted catalogue of that name left behind. A refusal is reported in the reply (`success` false, `error_message`), not as a status. Refused: a name that cannot be a folder's name, a name already in the list, a folder that is there and not empty, a folder that cannot be made. |
| `OpenCatalogue` | [CatalogueIdRequest](#catalogueidrequest) | [CatalogueActionResponse](#catalogueactionresponse) | Switches the server to another catalogue: the reply says `restarting` and the server starts again on it. Opening the one already open succeeds and restarts nothing. The folder is not checked here: when it turns out unusable the restarted server runs on an empty stand-in and GetCurrentCatalogue says why. A refusal is reported in the reply (`success` false, `error_message`), not as a status. Refused: an id that is not in the list. |
| `SetDefaultCatalogue` | [CatalogueIdRequest](#catalogueidrequest) | [CatalogueActionResponse](#catalogueactionresponse) | Makes a catalogue the one a launch opens. Nothing restarts. A refusal is reported in the reply (`success` false, `error_message`), not as a status. Refused: an id that is not in the list. |
| `RenameCatalogue` | [RenameCatalogueRequest](#renamecataloguerequest) | [CatalogueActionResponse](#catalogueactionresponse) | Renames a catalogue and its folder, which carry the same name. The locations inside the folder follow. A catalogue that is not open is renamed before the reply. The open one is checked now, the reply says `restarting`, and the rename is done as the server starts again on it; if it fails then, CurrentCatalogue.notice says so. The same name succeeds and changes nothing. A refusal is reported in the reply (`success` false, `error_message`), not as a status. Refused: an id that is not in the list, a name that cannot be a folder's name, a name already in the list, a folder of the new name already there, the catalogue's folder not where the list has it, the catalogue open in another server. |
| `MoveCatalogue` | [MoveCatalogueRequest](#movecataloguerequest) | [CatalogueActionResponse](#catalogueactionresponse) | Moves a catalogue's folder to <parent>/<name>; the name stays. Across volumes the folder is copied, the copy checked, and the original removed. A catalogue that is not open is moved before the reply, however long the copy takes. The open one is checked now, the reply says `restarting`, and the move is done as the server starts again on it; if it fails then, CurrentCatalogue.notice says so. A move to where it already is succeeds and changes nothing. A refusal is reported in the reply (`success` false, `error_message`), not as a status. Refused: an id that is not in the list, an empty `parent`, a place inside the catalogue itself, <parent>/<name> already there, the catalogue's folder not where the list has it, the catalogue open in another server, a copy that failed (nothing is moved then). |
| `DeleteCatalogue` | [CatalogueIdRequest](#catalogueidrequest) | [CatalogueActionResponse](#catalogueactionresponse) | Deletes a catalogue: its database, caches, edits and links go, and it leaves the list. Imported photos are never deleted: when there are any, their folder is left in place and `kept_folder` and `kept_files` say where and how many. Linked photos' originals are not touched. A folder that is gone, or holds something else now, is left alone and only the list entry goes. A catalogue that is not open is deleted before the reply. For the open one the reply says `restarting` and what will be kept, and the deletion is done as the server starts again on another catalogue. A refusal is reported in the reply (`success` false, `error_message`), not as a status. Refused: an id that is not in the list, the catalogue open in another server. |
| `LocateCatalogue` | [LocateCatalogueRequest](#locatecataloguerequest) | [CatalogueActionResponse](#catalogueactionresponse) | Records that a catalogue's folder is somewhere else now, after it was moved or renamed outside the app. The folder must hold that same catalogue. When the folder's name differs and no other catalogue has it, the catalogue takes the folder's name. When it is the catalogue this server failed to open, the reply says `restarting` and the server starts again on it. A refusal is reported in the reply (`success` false, `error_message`), not as a status. Refused: an id that is not in the list, the catalogue open in this server, a folder that holds no catalogue, a folder that holds another catalogue. |
| `AddToCatalogue` | [AddToCatalogueRequest](#addtocataloguerequest) | [AddToCatalogueResponse](#addtocatalogueresponse) | Adds files and folders to the open catalogue, one choice for the whole list: import or link. Import copies every photo, folders searched to any depth and hidden files left out, into <catalogue>/vurio/<yyyy-mm-dd>/ (the day taken, else the day the file was created). The originals stay as they are. A file with a name already taken that day is stored as "name (2).jpg". Link leaves everything in place: a file gets a symbolic link in <catalogue>/linked/, a folder becomes a location of its own. The reply comes when the copies or links are made; the new photos appear in the library as the scan that follows finds them. `success` is false only when no catalogue is open; what went wrong with single files is in `failed`, and the rest are still added. |

## Messages

### SessionRequest

Asks for the pairing lock.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `client_description` | `string` | Free-form client identity for the server log (e.g. "VURIO pid 1234"). |

### SessionEvent

A sign that the pairing stands. The first is written as soon as the lock
is taken, then one about every second until the client closes the stream
or the server shuts down.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `timestamp_ms` | `int64` | Unix milliseconds at the server when the event was written. |

### HandshakeRequest

The cookie and the client's build identity.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `cookie` | `string` | The server's startup cookie, as read from its cookie file. Compared in full; a wrong or empty one is refused. |
| 2 | `client_version` | `string` | The client's version, e.g. "1.4.0". Must equal the server's. Empty is refused as a version mismatch. |
| 3 | `client_commit` | `string` | The commit the client was built from. Must equal the server's. Empty is refused as a version mismatch. |
| 4 | `client_branch` | `string` | The branch the client was built from. Logged and quoted in the mismatch message only; not checked. |
| 5 | `client_dirty` | `bool` | True when the client was built from a tree with uncommitted changes. Logged only; not checked. |

### HandshakeResponse

The session token, or why pairing was refused.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | True when the client is paired and `session_token` is set. |
| 2 | `session_token` | `string` | The token to send in the "x-vurio-token" metadata header of every other call. The same for the life of this server process. "" when `ok` is false. |
| 3 | `error_message` | `string` | Why pairing was refused; "" when `ok` is true. One of three, told apart by how the text starts: "Handshake failed: invalid pairing cookie"; "VERSION_MISMATCH: " followed by both builds; "BUSY: instance already paired with " followed by the holder's `client_description`. Clients match on those prefixes. |
| 4 | `server_version` | `string` | The server's version. Set whenever the cookie was valid, whether or not pairing then succeeded; "" when the cookie was refused, so an unpaired caller learns nothing about the build. |
| 5 | `server_commit` | `string` | The commit the server was built from. "" when the cookie was refused. |
| 6 | `server_branch` | `string` | The branch the server was built from. "" when the cookie was refused. |
| 7 | `server_dirty` | `bool` | True when the server was built from a tree with uncommitted changes. False when the cookie was refused. |

### GetConfigRequest

Asks for the settings.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `key` | `string` | Not read by the server: every setting is returned whatever is sent here. Leave it empty. |

### GetConfigResponse

The settings.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `json_payload` | `string` | A JSON object with one member per setting, named by the setting's key (e.g. "logging.level"). Each member is an object of four strings: `value` (the value as text: "true" or "false", a whole number, a number with six decimals, or the text itself), `description` (a line for the user), `longDescription` (a paragraph; may be empty) and `options` (the values the setting takes, separated by ", "; "" when it takes any). The set of keys depends on the build. No published schema describes this text yet. |

### UpdateConfigRequest

One setting to change.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `key` | `string` | The setting's key, as GetConfig names it. An unknown key is refused. |
| 2 | `value_json` | `string` | The new value as plain text, not JSON, despite the field's name. A true-or-false setting takes true, 1, yes, on, false, 0, no or off, in any case; a whole number or number setting takes its digits with nothing after them; a text setting takes the text as it is, so quotation marks sent here become part of the value. |

### UpdateConfigResponse

What became of the change.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True when the value was set and the configuration saved. |
| 2 | `error_message` | `string` | "Failed to parse or set configuration value for key: " and the key when the change was refused; "" otherwise. It does not say which of the reasons applied. |

### RegisterLocationRequest

The folder to register.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `path` | `string` | Absolute path of the folder. Empty is refused. |
| 2 | `edits_root` | `string` | Folder for the location's edit files (sidecars). Empty: the location itself. Refused (`success` false, nothing registered) when it is, holds or lies inside another location or another location's edits folder. Created when it does not exist. Ignored while the server's edit store is not running. |

### RegisterLocationResponse

What became of the registration.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True: the location is registered and its scan was started. |
| 2 | `error_message` | `string` | Why the request was refused; "" otherwise. Also set with `success` true when the location was registered but `edits_root` could not be applied (its volume is not mounted, or the folder is not writable). |

### DeregisterLocationRequest

The location to remove.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `path` | `string` | The location's path, as registered. |
| 2 | `delete_adjustment_files` | `bool` | True: the location's edit files (sidecars) are deleted from disk as well. False: they are kept, and an edit still waiting to be written is written first if its folder can be reached. The catalogue forgets the edits either way. |

### DeregisterLocationResponse

What became of the removal.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True: the location was registered and is now removed. |
| 2 | `error_message` | `string` | Why the location was not removed; "" otherwise. |
| 3 | `adjustment_files_deleted` | `int32` | Number of edit files deleted from disk. 0 unless `delete_adjustment_files` was set. |

### ChangePathRequest

A location and the path it has now.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `old_path` | `string` | The location's path, as registered. A trailing slash more or less is accepted. |
| 2 | `new_path` | `string` | Absolute path of the folder that holds the location's files now. It must exist and be a folder. |

### ChangePathResponse

What became of the path change.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True: every file of the location now has its path under `new_path` and the location is registered there. False with `files_updated` above 0: some files were rewritten and some were not. |
| 2 | `error_message` | `string` | Why the request was refused, or how many files could not be rewritten; "" otherwise. |
| 3 | `files_updated` | `int32` | Number of files whose stored path was rewritten. 0 when refused. |

### LocateMissingFileRequest

A file of a disconnected location and where the user found it.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `member_path` | `string` | path of a member file as stored in the DB (on the disconnected location) |
| 2 | `located_path` | `string` | the file the user pointed to on disk |

### LocateMissingFileResponse

What became of the relink.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True: at least one file of the location was relinked. |
| 2 | `error_message` | `string` | Why the request was refused; "" otherwise. May be set with `success` true when some files could not be relinked. |
| 3 | `files_updated` | `int32` | Number of files whose stored path was rewritten. |
| 4 | `old_path` | `string` | The location's root before the relink. "" when the request was refused before the root was known. |
| 5 | `new_path` | `string` | The root taken from `located_path`. "" when the request was refused before it was known. Set even when the relink itself was then refused. |

### GetStatusRequest

Takes nothing.

### GetStatusResponse

The locations and the progress counts. Every count is of the open
catalogue as a whole, not of one location.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `registered_dirs` | list of `string` | Path of every registered location, as registered. In no particular order; the order may differ between calls. |
| 2 | `scanned_files_count` | `int32` | Files the scan has found. |
| 3 | `processed_files_count` | `int32` | Files whose analysis is finished: analysed with success, or left out on purpose (an image below the smallest size the catalogue takes). |
| 4 | `error_files_count` | `int32` | Files whose analysis failed. Files that are queued, or were put off because the server was busy, are not counted. |
| 5 | `thread_count` | `int32` | Tasks running on the server's worker threads now. |
| 6 | `max_threads` | `int32` | The most tasks the server runs at once, as currently limited. |
| 7 | `duplicate_groups_count` | `int32` | Duplicate groups found. |
| 8 | `ejected_dirs` | list of `string` | The folders ejected files are moved to: up to three per location (duplicates, failed files, ignored files). The list does not say which location or kind a folder belongs to. |
| 9 | `duplicate_files_count` | `int32` | Files that are duplicates of another: the members of all groups, not counting the one file each group keeps. |
| 10 | `duplicate_finding_total` | `int32` | Files that are to be compared for duplicates: the ones analysed with success. |
| 11 | `duplicate_finding_completed` | `int32` | How many of `duplicate_finding_total` have been compared. |
| 12 | `is_paused` | `bool` | True while the user has paused background processing. |
| 13 | `repair_total` | `int32` | DF-5: edge re-discovery ("realignment") currently in flight — the queue drained after a discovery-correctness fix, or files that finished behind the id watermark. Both are 0 whenever no repair episode is running, which is the signal the UI uses to hide the indicator entirely. |
| 14 | `repair_completed` | `int32` | How many of `repair_total` are done. 0 when no repair is running. |
| 15 | `face_scan_total` | `int32` | FACE-1 sweep progress: eligible images vs images already face-scanned at the current version. Rendered as a thin overlay on the status bar (the repair-indicator pattern); equal (or zero) = hidden. Both stay 0 when media.face.enabled is off. |
| 16 | `face_scan_completed` | `int32` | How many of `face_scan_total` have been scanned for faces. 0 while face scanning is switched off. |
| 17 | `edits_roots` | list of `string` | ADJ-1: parallel to registered_dirs — the effective edits folder of each location ("" when it is the location itself). |

### FaceClusterInfo

A face cluster: the faces the face scan takes to be one person.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `int32` | The cluster's id. It ends when the cluster is merged away or dissolved. |
| 2 | `name` | `string` | The person's name; empty when the cluster is not named. |
| 3 | `face_count` | `int32` | How many faces are in the cluster. |
| 4 | `file_count` | `int32` | How many different photographs those faces are in. |
| 5 | `cover_file_path` | `string` | The photograph the cover face is in. The client crops it with the box below. When the cover's photograph is no longer in the catalogue, the best face that still has one stands in. Empty when no face of the cluster has a photograph. |
| 6 | `cover_x` | `double` | Left edge of the cover face's box, as a fraction of the photograph's width (0 to 1, from the left). |
| 7 | `cover_y` | `double` | Top edge of the box, as a fraction of the photograph's height (0 to 1, from the top). |
| 8 | `cover_w` | `double` | Width of the box, as a fraction of the photograph's width. |
| 9 | `cover_h` | `double` | Height of the box, as a fraction of the photograph's height. |
| 10 | `hidden` | `bool` | The cluster is hidden from the list of people (SetFaceClusterHidden). |
| 11 | `aliases` | list of `string` | The person's other names ("mom", "ma"). Search finds the person by any of them. Empty for an unnamed cluster. |
| 12 | `cover_pinned` | `bool` | The cover was chosen by the user (SetFaceClusterCover) and is not replaced by a better face. |
| 13 | `cover_face_id` | `int32` | The face that is the cover now; 0 when the cluster has none. |
| 14 | `person_id` | `int32` | The person the cluster is named as; 0 when it is not named. The faces mask of an edit names people by this id. |

### ListFaceClustersRequest

Which clusters to list.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `include_hidden` | `bool` | List hidden clusters too. |

### ListFaceClustersResponse

The clusters.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `clusters` | list of [FaceClusterInfo](#faceclusterinfo) | Largest cluster first, then by id. Empty when the catalogue could not be read. |

### NameFaceClusterRequest

The name to give a cluster.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `cluster_id` | `int32` | The cluster. |
| 2 | `name` | `string` | The person's name. Empty clears the name; `aliases` is then ignored. |
| 3 | `aliases` | list of `string` | The person's other names. They replace the ones stored: an empty list removes them all. A name another person already has is left out without an error. |

### MergeFaceClustersRequest

The clusters to merge into one.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `target_id` | `int32` | The cluster that stays. |
| 2 | `source_ids` | list of `int32` | The clusters whose faces move into the target. Ids that name no cluster are ignored; at least one must exist. |

### SetFaceClusterHiddenRequest

A cluster to hide or show.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `cluster_id` | `int32` | The cluster. |
| 2 | `hidden` | `bool` | True hides it, false shows it again. |

### FaceClusterActionResponse

Whether a change to the people was made.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False when the change was refused or could not be saved. |
| 2 | `error_message` | `string` | Why, in a short English sentence, when success is false; empty otherwise. |
| 3 | `purged_faces` | `int32` | How many faces a merge set loose because they fit the merged cluster worse than the setting media.face.mergePurgeCutoff allows. Set by NameFaceCluster and MergeFaceClusters only. 0 when nothing fell below it or the setting is 0. |

### ClusterFaceInfo

One face of a cluster.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `face_id` | `int32` | The face's id. |
| 2 | `file_path` | `string` | The photograph the face is in; empty when it is no longer in the catalogue. The client crops it with the box below. |
| 3 | `x` | `double` | Left edge of the face's box, as a fraction of the photograph's width (0 to 1, from the left). |
| 4 | `y` | `double` | Top edge of the box, as a fraction of the photograph's height (0 to 1, from the top). |
| 5 | `w` | `double` | Width of the box, as a fraction of the photograph's width. |
| 6 | `h` | `double` | Height of the box, as a fraction of the photograph's height. |
| 7 | `quality` | `double` | How good the face is for recognition; higher is better. |
| 8 | `fit` | `double` | How well the face matches the rest of its cluster: a cosine similarity, 1 is a perfect match. |
| 9 | `suspect` | `bool` | The fit is below the setting media.face.mergePurgeCutoff: the face may be someone else. It is only marked for the user to look at; nothing removes it. The pinned cover is never suspect. |

### ListClusterFacesRequest

A page of one cluster's faces.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `cluster_id` | `int32` | The cluster. |
| 2 | `offset` | `int32` | How many faces to skip. |
| 3 | `limit` | `int32` | The most faces to return. 0 or less means 200. |

### ListClusterFacesResponse

The faces of the page.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `faces` | list of [ClusterFaceInfo](#clusterfaceinfo) | Best quality first. Empty for a cluster that does not exist. |
| 2 | `total` | `int32` | How many faces the cluster has in all. |

### RemoveFaceFromClusterRequest

The face to take out of its cluster.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `face_id` | `int32` | The face, a ClusterFaceInfo.face_id. |

### DissolveFaceClusterRequest

The cluster to dissolve.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `cluster_id` | `int32` | The cluster. |

### SetFaceClusterCoverRequest

The face to pin as a cluster's cover.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `cluster_id` | `int32` | The cluster. |
| 2 | `face_id` | `int32` | The face. It must be in the cluster. |

### GetGroupIndexRequest

The group to look up.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `group_id` | `string` | The group's id, a DuplicateGroup.group_id. Text that is not a number answers found false. |

### GetGroupIndexResponse

Where the group is in the list.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `found` | `bool` | False when the group no longer exists; `index` is then 0. |
| 2 | `index` | `int32` | The group's row, counted from 0, in GetDuplicateGroups order: the `offset` that makes it the first group of a page. Groups with fewer than two members are counted. |

### GetEligibleDuplicatePathsRequest

How close to its representative a member must be to be listed.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `tightness` | `double` | The largest distance from the representative that is still listed, where distance is 1 minus DuplicateFile.similarity_score. 0 lists exact duplicates only. A member with a score of 0 or less counts as distance 0. |

### DuplicatePathsResponse

A list of file paths.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_paths` | list of `string` | Absolute paths. Newest group first, and within a group the best match first: the order the duplicate list shows them. |

### GetGroupsRequest

A page of duplicate groups.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `limit` | `int32` | The most groups to return. 0 or less means 100. |
| 2 | `offset` | `int32` | How many groups to skip. Below 0 means 0. |

### DuplicateFile

A photograph as a member of a duplicate group.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The file's id in the catalogue, a whole number as text. |
| 2 | `file_path` | `string` | The file's absolute path. For an ejected file, its place in the eject folder. |
| 3 | `size_bytes` | `int64` | The file's size in bytes. |
| 4 | `resolution` | `string` | Never filled: always empty. Use display_width and display_height. |
| 5 | `is_representative` | `bool` | The member the group is shown by and the others are compared with. One per group. |
| 6 | `similarity_score` | `double` | How alike the file and the representative are, 0 to 1. 1 for the representative itself. |
| 7 | `is_ejected` | `bool` | The file lies in an eject folder. |
| 8 | `cached_thumbnail_path` | `string` | The thumbnail file to use for a 256-pixel tile, a path on the server's machine. Empty when no thumbnail has been made yet. |
| 9 | `is_available` | `bool` | False when the volume the file is on is disconnected. |
| 10 | `display_width` | `int32` | The width in pixels the photograph is shown at: turned upright, with the crop and rotation of its edit applied. 0 when not known; the client then draws a square tile. |
| 11 | `display_height` | `int32` | The height in pixels, as display_width. |
| 12 | `cached_thumbnails` | list of [CachedThumbnail](#cachedthumbnail) | Every thumbnail file that exists for the file at its current revision, so the client can take the smallest one that covers its tile. Empty when none has been made yet. |
| 13 | `render_revision` | `int32` | The revision of the file's edit; 0 when it has no edit. It changes with every saved edit, so a client keeps it in the key of whatever it caches for the file. |

### CachedThumbnail

One thumbnail file of a photograph.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `path` | `string` | The thumbnail file, a path on the server's machine. |
| 2 | `size` | `int32` | The thumbnail's size class in pixels: 128, 256, 512 or 1024. |

### DuplicateGroup

A set of photographs the duplicate finder takes to be the same picture.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `group_id` | `string` | The group's id, a whole number as text. A rebuild of the groups keeps the id of a group whose representative is still in it. |
| 2 | `files` | list of [DuplicateFile](#duplicatefile) | The members, most alike first; the representative leads. |

### GetGroupsResponse

A page of duplicate groups.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `groups` | list of [DuplicateGroup](#duplicategroup) | The groups of the page that have two or more members. |
| 2 | `total_groups` | `int32` | How many groups there are in all, those with fewer than two members included. `offset` runs over this count. |

### GetDayGroupsRequest

A page of the day view, with an optional search and people filter.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `limit` | `int32` | The most days to return. 0 or less means 30. |
| 2 | `offset` | `int32` | How many days to skip, counted from the newest. Below 0 means 0. |
| 3 | `files_per_day` | `int32` | The most photographs to return for each day; the rest come from GetDayFiles. 0 or less returns them all. |
| 4 | `search_query` | `string` | What to search for, in the user's words ("beach at sunset", "iso 100 last summer", a person's name). Empty means no search. The server splits it into a part matched against what the pictures show and facts matched against EXIF data, places and people. With a query, only the matches are listed, each on its own capture day. |
| 5 | `search_include_ai` | `bool` | Let the query be answered by what the pictures show. The three search_include_ fields choose which parts of the search run: one switched off is left out of the query, which then runs on the others alone. All three false means all three on. |
| 6 | `search_include_exif` | `bool` | Let the query be answered by EXIF facts: camera, ISO, aperture, date, place. See search_include_ai. |
| 7 | `filter_cluster_id` | `int32` | Lists only the photographs with a face of this cluster (a FaceClusterInfo.id). 0 means no filter. With a query as well, a photograph must satisfy both. Like a query, it lists each match on its own day and nothing is folded. |
| 8 | `search_include_face` | `bool` | Let the query be answered by face facts: people's names and how many faces a photograph has. See search_include_ai. |

### DayFile

A photograph in the day view.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The file's id in the catalogue, a whole number as text. |
| 2 | `file_path` | `string` | The file's absolute path. For an ejected file, its place in the eject folder. |
| 3 | `taken_time` | `string` | The file's own capture time, "YYYY-MM-DD HH:MM:SS", with no time zone: the EXIF date and time, else the file's modification time, else the time it was scanned. |
| 4 | `size_bytes` | `int64` | The file's size in bytes; 0 when not known. |
| 5 | `cached_thumbnail_path` | `string` | The thumbnail file to use for a 256-pixel tile, a path on the server's machine. Empty when none has been made yet. |
| 6 | `is_ejected` | `bool` | The file lies in an eject folder. |
| 7 | `is_available` | `bool` | false when the volume this file lives on is disconnected |
| 8 | `group_id` | `string` | The duplicate group the file is in, a DuplicateGroup.group_id; empty when it is in none. |
| 9 | `is_representative` | `bool` | The file is its group's representative. False when it is in no group. |
| 10 | `similarity_score` | `double` | How alike the file and its group's representative are, 0 to 1; 0 when it is in no group. |
| 11 | `display_width` | `int32` | The width in pixels the photograph is shown at; see DuplicateFile.display_width. 0 when not known. |
| 12 | `display_height` | `int32` | The height in pixels, as display_width. |
| 13 | `matched_ai` | `bool` | The query matched what the picture shows. The three matched_ fields say which parts of the search let this file in; more than one can be true. All false when there is no query, also when only filter_cluster_id is set. |
| 14 | `matched_exif` | `bool` | The file satisfied the query's EXIF facts. See matched_ai. |
| 15 | `matched_face` | `bool` | The file satisfied the query's face facts. See matched_ai. |
| 16 | `cached_thumbnails` | list of [CachedThumbnail](#cachedthumbnail) | Every thumbnail file that exists for the file; see DuplicateFile.cached_thumbnails. |
| 17 | `place_label` | `string` | PLACE-1: where the photo was taken, most specific first ("Fairy Falls · Yellowstone National Park · Wyoming"); empty when the file has no GPS fix or it has not been resolved yet. |
| 18 | `render_revision` | `int32` | The revision of the file's edit, 0 when it has none; see DuplicateFile.render_revision. |
| 19 | `ejected_folded` | `bool` | The file is ejected and folded: by hand (SetDayEjectFold), or because it was ejected longer ago than EjectSettings allows. The client does not show it on its own; it is one of the day's DayGroup.folded_ejected. Never set while a search or a people filter is active. |

### DayGroup

One day of the day view.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `day` | `string` | The day, "YYYY-MM-DD". |
| 2 | `files` | list of [DayFile](#dayfile) | The day's photographs, earliest first. A duplicate group stands at its representative's time: the representative, then the other members, most alike first. With a search, each match stands at its own time. Only the first files_per_day of them when that is set. |
| 3 | `total_files` | `int32` | How many photographs the day has in all, folded ones included; with a search, how many match. |
| 4 | `folded_ejected` | `int32` | How many of total_files are folded ejected photographs, over the whole day and not only the files returned. 0 while a search or a people filter is active. |
| 5 | `unfolded_ejected` | `int32` | How many of total_files are ejected photographs still shown on their own (the ones SetDayEjectFold would fold), over the whole day. 0 while a search or a people filter is active. |

### EjectSettings

When an ejected photograph is folded into its day's single restore tile.
Stored in the catalogue.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `fold` | `bool` | Fold ejected photographs by themselves once fold_after_hours have passed. Off: an ejected photograph is shown on its own until it is folded by hand. |
| 2 | `fold_after_hours` | `int32` | How long after its eject, or after it was last unfolded by hand, a photograph is folded, in hours. 0: at once. 0 to 87600. |

### RestoreDayEjectedRequest

The day whose folded ejected photographs to restore.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `day` | `string` | The day, "YYYY-MM-DD", a DayGroup.day. |

### SetDayEjectFoldRequest

A day whose ejected photographs to fold or unfold by hand.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `day` | `string` | The day, "YYYY-MM-DD", a DayGroup.day. |
| 2 | `folded` | `bool` | True: every ejected photo of the day still shown on its own is folded into the day's tile and stays there until unfolded or restored. False: every folded one is shown on its own again; with automatic folding on (EjectSettings.fold) it folds again once EjectSettings.fold_after_hours have passed since this call, with it off it stays shown. |

### SetDayEjectFoldResponse

What a fold or unfold changed.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `changed` | `int32` | How many photos changed state. 0 is not an error: nothing was left to fold or unfold. |
| 2 | `folded_ejected` | `int32` | The day's folded ejected photographs after the change, as DayGroup.folded_ejected outside a search. |
| 3 | `unfolded_ejected` | `int32` | The day's ejected photographs still shown on their own after the change, as DayGroup.unfolded_ejected outside a search. |

### GetDayGroupsResponse

A page of the day view and what the search did.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `days` | list of [DayGroup](#daygroup) | The days of the page, newest first. Empty when a search matched nothing. |
| 2 | `total_days` | `int32` | How many days there are in all; with a search, how many have a match. |
| 3 | `search_used_ai` | `bool` | The query was matched against what the pictures show. The three search_used_ fields say which parts of the search ran for the query; all false when there is no query. Which part let a file in is on DayFile.matched_ai and its neighbours. |
| 4 | `search_used_exif` | `bool` | EXIF facts were found in the query and applied. See search_used_ai. |
| 6 | `search_used_face` | `bool` | Face facts (people's names, face counts) were found in the query and applied. See search_used_ai. |
| 5 | `search_parse_degraded` | `bool` | The query was read by the simple pattern reader although the language model was meant to read it (it failed, took too long, or its answer was refused). Facts may be understood more coarsely: camera model names, for one, are only understood by the model. The client can say so. |
| 7 | `search_match_count_ai` | `int32` | How many of the listed matches the query matched by what the picture shows. The three counts are taken after filter_cluster_id has been applied. A file let in by two parts counts in both, so they do not add up to the total. 0 when there is no query. |
| 8 | `search_match_count_exif` | `int32` | How many of the listed matches satisfied the query's EXIF facts. See search_match_count_ai. |
| 9 | `search_match_count_face` | `int32` | How many of the listed matches satisfied the query's face facts. See search_match_count_ai. |

### GetDayFilesRequest

A page of one day's photographs.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `day` | `string` | The day, "YYYY-MM-DD", a DayGroup.day. Required. |
| 2 | `offset` | `int32` | How many of the day's photographs to skip, in DayGroup.files order. Below 0 means 0. |
| 3 | `limit` | `int32` | The most photographs to return. 0 or less means 60. |
| 4 | `search_query` | `string` | The query the day list was fetched with, or empty; see GetDayGroupsRequest.search_query. The search is answered again for this call. |
| 5 | `search_include_ai` | `bool` | As sent to GetDayGroups; see GetDayGroupsRequest.search_include_ai. |
| 6 | `search_include_exif` | `bool` | As sent to GetDayGroups; see GetDayGroupsRequest.search_include_exif. |
| 7 | `filter_cluster_id` | `int32` | As sent to GetDayGroups; see GetDayGroupsRequest.filter_cluster_id. 0 means no filter. |
| 8 | `search_include_face` | `bool` | As sent to GetDayGroups; see GetDayGroupsRequest.search_include_face. |

### GetDayFilesResponse

A page of one day's photographs.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `files` | list of [DayFile](#dayfile) | The photographs of the page, in DayGroup.files order. |
| 2 | `total_files` | `int32` | How many photographs the day has in all; with a search, how many match. |
| 3 | `search_used_ai` | `bool` | See GetDayGroupsResponse.search_used_ai. |
| 4 | `search_used_exif` | `bool` | See GetDayGroupsResponse.search_used_exif. |
| 5 | `search_parse_degraded` | `bool` | See GetDayGroupsResponse.search_parse_degraded. |
| 6 | `search_used_face` | `bool` | See GetDayGroupsResponse.search_used_face. |
| 7 | `folded_ejected` | `int32` | The day's DayGroup.folded_ejected. |
| 8 | `unfolded_ejected` | `int32` | The day's DayGroup.unfolded_ejected. |

### EjectDuplicatesRequest

The files to eject.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_paths` | list of `string` | Absolute paths of files in the catalogue, as the lists return them. The client sends them in chunks to show progress. |

### EjectDuplicatesResponse

What an eject did, file by file in counts.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True when at least one file was ejected, or when none failed and at least one was skipped. False for an empty request. |
| 2 | `success_count` | `int32` | How many files are now in an eject folder, those that already were included. |
| 3 | `failure_count` | `int32` | How many files could not be ejected: not in the catalogue, not on the disk, the move failed, or the catalogue could not be updated. |
| 4 | `error_message` | `string` | Why the last failed file failed, in English; empty when none failed. Earlier failures are in the server's log only. |
| 5 | `skipped_unavailable` | `int32` | How many files were left alone because their volume is disconnected. Not counted as failures. |

### UndoEjectDuplicatesRequest

The ejected files to restore.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_paths` | list of `string` | Absolute paths of ejected files: where each lies now in the eject folder, or where it was before the eject. Ignored when undo_all is set. |
| 2 | `undo_all` | `bool` | Restore every ejected file the catalogue has a record of, whatever file_paths holds. |

### UndoEjectDuplicatesResponse

What a restore did, file by file in counts.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True when at least one file was restored or none failed. So true for an empty request and when every file was skipped. |
| 2 | `success_count` | `int32` | How many files were moved back. |
| 3 | `failure_count` | `int32` | How many files could not be restored: no record of the eject, the ejected file is gone, the move failed, or the catalogue could not be updated. |
| 4 | `error_message` | `string` | Why the last failed file failed, in English. Empty when none failed, and also when the only failures were ejected files gone from the disk. |
| 5 | `skipped_unavailable` | `int32` | How many files were left alone because the volume of the eject folder or of the original place is disconnected. Not counted as failures. |

### DuplicateGroupUpdate

One message of the SubscribeToDuplicateUpdates stream.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `type` | [DuplicateGroupUpdate.UpdateType](#duplicategroupupdateupdatetype) | What changed. |
| 2 | `index` | `int32` | The group's row in GetDuplicateGroups order, for ADDED and UPDATED. Always 0 as the server stands, since only RELOAD is sent. |
| 3 | `group` | [DuplicateGroup](#duplicategroup) | The group as it now is, for ADDED and UPDATED. Not set as the server stands, since only RELOAD is sent. |

### ListAuditEventsRequest

Which trail, which kind of event and which page.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `app` | `bool` | false: the open catalogue's trail. true: the app's. |
| 2 | `event` | `string` | Only this kind of event ("eject", "edit", "catalogue.rename", ...); empty for every kind. |
| 3 | `before_id` | `int64` | Continue below the row with this id (the last one of the page before); 0 starts at the newest. |
| 4 | `limit` | `int32` | Rows wanted: 1 to 500, 100 when 0. |

### AuditEventRecord

One row of an audit trail: one thing that was done.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `int64` | The row's number in its trail. Rows are numbered in the order they were written, so a higher id is a later event. Pass the last one of a page as `before_id` for the next. |
| 2 | `event` | `string` | The kind of event. In a catalogue's trail: "eject", "restore", "purge", "export", "edit", "edits.root", "catalogue.add", "location.add", "location.remove", "location.move", "file.relink", "recipe.save", "recipe.update", "recipe.delete", "recipe.archive", "recipe.import". In the app's: "catalogue.create", "catalogue.open", "catalogue.default", "catalogue.rename", "catalogue.move", "catalogue.delete", "catalogue.locate". More kinds may be added. |
| 3 | `file_id` | `int32` | The file the event is about, as the catalogue numbered it then; 0 when the event is not about one file. Not a reference: the row outlives the file. |
| 4 | `file_path` | `string` | The path before the event (a file, a location, a catalogue's folder); empty when there is none (a recipe). |
| 5 | `detail_json` | `string` | A JSON object; its keys depend on `event`. |
| 6 | `actor` | `string` | Who asked: the client's address today; empty when the server acted on its own. |
| 7 | `occurred_at` | `string` | UTC, ISO 8601: "YYYY-MM-DDTHH:MM:SSZ". |

### ListAuditEventsResponse

A page of an audit trail.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `events` | list of [AuditEventRecord](#auditeventrecord) | The rows, newest first. Empty past the end of the trail. |
| 2 | `total` | `int64` | Rows the trail holds for this filter, whatever the page. |
| 3 | `has_more` | `bool` | True when rows older than the last one here exist. |
| 4 | `kinds` | list of `string` | Every kind of event the trail holds, for a filter. |

### Empty

Nothing: a call that takes or returns no data.

### AdvancedActionResponse

The outcome of a maintenance action. The call itself answers OK; whether
the action worked is said here.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True when the action was done. For an eject, an undo and the purge, which work file by file: true when at least one file was done or none failed, so true with a non-zero `failure_count` means some files were left. |
| 2 | `success_count` | `int32` | Files done. Filled only by the ejects, their undos and the purge; 0 from every other call. |
| 3 | `failure_count` | `int32` | Files that could not be done and were left as they were. Filled only by the ejects, their undos and the purge; 0 from every other call. |
| 4 | `error_message` | `string` | Why the action failed, in English, for a log or an alert. Empty on success. For an eject, an undo and the purge: the reason the last failed file was left, whenever `failure_count` is not 0. |
| 5 | `skipped_unavailable` | `int32` | Files left as they are because their drive is not connected. They are neither done nor failed; run the call again with the drive connected. Filled only by the undos of the bulk ejects. |

### IntegrityCheckStatusResponse

The progress of the integrity check that is running, or the result of the
last one.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `running` | `bool` | True from the start of a check until its last phase ends or it fails. |
| 2 | `progress` | `int32` | Per cent, 0 to 100. Not steady: it reaches 100 when the clean-up is done and starts again from 0 for each of the two phases that follow (RAW metadata, place names). |
| 3 | `total_files` | `int32` | Files the current phase has to look at: every file of the catalogue while their existence is checked, then the files each later phase works on. 0 while a phase is counting. |
| 4 | `processed_files` | `int32` | Files of `total_files` the current phase has looked at. Updated every 50 files during the existence check. |
| 5 | `files_removed` | `int32` | Files whose records were removed from the catalogue because the file is no longer on disk. |
| 6 | `groups_removed` | `int32` | Duplicate groups removed because one member or none was left. A group can be counted twice. |
| 7 | `thumbnails_removed` | `int32` | Thumbnails deleted, file and record, because their photograph is no longer in the catalogue. |
| 8 | `artifacts_removed` | `int32` | Analysis records (embeddings and the like) removed because their photograph is no longer in the catalogue. |
| 9 | `errors_removed` | `int32` | Processing error records removed: those of files no longer in the catalogue and those of files that have since been processed. |
| 10 | `current_phase` | `string` | What the check is doing, in English, to show as it is; the wording may change. "Complete" when it ended well, "Failed: " and the reason when it did not, empty when none has run. |
| 11 | `files_unreachable` | `int32` | Files left as they are because their drive is not connected or their location's folder could not be read. Run the check again with the drive connected to have them looked at. |

### ClearCachesResponse

The outcome of ClearAllCaches.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True when both the thumbnail files and the preview files were deleted. |
| 2 | `thumbnail_cache_cleared` | `bool` | True when the thumbnail files were deleted. |
| 3 | `disk_cache_cleared` | `bool` | True when the preview files were deleted. |
| 4 | `error_message` | `string` | Set only when the clearing stopped on an unexpected error; empty otherwise, also when one of the two flags is false. |

### ConfigurePurityOrderRequest

The order of the tests that choose which file of a duplicate group to
keep.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `purity_order` | `string` | The tests, first one first, separated by commas: "CAMERA_RAW" (a RAW file wins), "EXIF_CAPTURE_DATE" (a file with a capture date wins, then the earlier date), "FILE_SIZE" (the larger file wins). Upper or lower case, spaces ignored. A test left out is not used; files still equal are settled by the lower file id. An unknown name is skipped. Empty, or with no known name, means "CAMERA_RAW, EXIF_CAPTURE_DATE, FILE_SIZE". |

### GetUserThemeResponse

The stored colour theme.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `theme` | `string` | The text SetUserTheme stored, as it was given; "os" when nothing was stored. |

### SetUserThemeRequest

The colour theme to store.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `theme` | `string` | The theme's name. The server stores any text and gives it back unchanged; "os" is what it answers before anything is stored. May be empty. |

### GetMediaRequest

Which image of which photograph.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph: its absolute path in the library. |
| 2 | `size` | `string` | GetThumbnail: the longer edge wanted, in pixels, as decimal text ("256"). Empty or not a number counts as 80, which gives 128. GetPreview: "full" for the full size; anything else, also empty, for the screen-sized preview. |
| 3 | `regenerate` | `bool` | GetThumbnail only: the cached thumbnail that would have been served is deleted and made again, because the client could not decode it. The answer is then UNAVAILABLE. GetPreview ignores it. |
| 4 | `render_revision` | `int32` | GetPreview with `size` "full": the revision to render. 0: the original, without edits, also for an edited photograph. Otherwise the photograph's current revision, or one this client or another asked for since the server started; any other is refused with ABORTED. Ignored by GetThumbnail and by the screen-sized preview: the server takes the photograph's current revision itself. |
| 5 | `background` | `bool` | GetPreview with `size` "full" only: nobody is looking at this photograph now. Its render waits behind the ones a user is waiting for. At most 4 full sizes wait at a time; the ones waiting longest are dropped without an event, and the client asks again if it still wants one. |

### CancelMediaRequest

The image that is no longer needed.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph, as it was asked for. |
| 2 | `type` | `string` | Which kind of image: "thumbnail_generator", "preview_generator" (the screen-sized preview) or "fullres_generator" (the full size). Any other text drops nothing. |
| 3 | `size` | `int32` | For "thumbnail_generator": the thumbnail size that was asked for, in pixels; it is rounded as GetThumbnail rounds it. 0 matches nothing GetThumbnail queues. For "fullres_generator": the `render_revision` that was asked for. For "preview_generator": not read. |

### MediaPathResponse

Where the image is.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | Absolute path, on the server's disk, of the file to show: a JPEG in the server's cache, or the photograph itself when it needs no conversion. A cache file may be deleted later; ask again when it cannot be read. |
| 2 | `is_full_resolution` | `bool` | True: the file is at the photograph's own resolution, either the original or a full-size render, and there is nothing larger to ask for. Always false from GetThumbnail. |
| 3 | `render_revision` | `int32` | GetThumbnail: the revision of the edits the thumbnail shows; 0: none. GetPreview "full": the revision that was asked for and is shown. GetPreview otherwise: the photograph's current revision. The pixels are without edits all the same: the viewer applies the edits. Not delivered with an answer other than OK. |
| 4 | `develop_fallback` | `bool` | GetPreview "full" only. True: the RAW file's sensor data could not be developed and the image was made from the preview the camera stored in the file. The client says so. |

### MediaReadyEvent

Something about a photograph, a volume or a location changed. Which fields
carry a value depends on `media_type`; the others are 0, false or "".

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph the event is about. For "availability" the volume's root; for "relink_offer" the location's registered path. |
| 2 | `media_type` | `string` | "thumbnail" \| "preview" \| "preview_full" \| "adjustments" \| "mask" (CHAIN-5: a detected mask finished) \| "export" (CHAIN-6: an export finished; success says how) \| "availability" (OFFLINE-1: a volume came or went; file_path is its root, e.g. "/Volumes/USB", success says whether it is mounted now) \| "relink_offer" (OFFLINE-1: see relink_to) |
| 3 | `success` | `bool` | "thumbnail", "preview", "preview_full", "export": true when the image or export was made; false when it could not be, and asking again starts another try unless the file has failed three times. "availability": true when the volume is mounted now. Always true for "adjustments", "mask" and "relink_offer". |
| 4 | `error_message` | `string` | Why it failed, when `success` is false for an image or an export; "" otherwise. |
| 5 | `size` | `int32` | "thumbnail": the size that was made, one of 128, 256, 512, 1024. 0 for every other event. |
| 6 | `render_revision` | `int32` | "adjustments": the photograph's edits changed and this is its new revision; 0 when it has no edits now. The client drops what it cached under the old revision. 0 for every other event, also for "preview_full": that event does not say which revision finished. |
| 7 | `display_width` | `int32` | "adjustments": width in pixels of the photograph as its edits now show it (after crop and rotation). 0 for every other event. |
| 8 | `display_height` | `int32` | "adjustments": height in pixels of the photograph as its edits now show it. 0 for every other event. |
| 9 | `relink_to` | `string` | "relink_offer": a volume that was just mounted holds the files of a disconnected location under another path. `file_path` is the location's registered path and this is the path it seems to have now, found when at least 4 in 5 of up to 20 sampled files are there. ChangePath with the two relinks it; nothing changes until the client asks. Sent once per mount. "" for every other event. |

### ExportSettings

The user's export settings (EXPORT-1). The app applies them when it
builds an ExportRequest; the server stores them and does not enforce
them.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `folder` | `string` | The export folder. Empty: the app's default, the user's Pictures folder. |
| 2 | `format` | `string` | "jpeg" \| "png" \| "tiff" \| "heic" \| "webp" \| "avif". Empty: the server's default. |
| 3 | `quality` | `int32` | 1..100; 0 = the server's default. |
| 4 | `limit_long_side` | `bool` | Whether the long side is limited. |
| 5 | `max_side` | `int32` | The long-side limit in pixels, used while limit_long_side is on. |
| 6 | `denoise` | `double` | AI finishing: the denoise strength 0..1 (0 = off). |
| 7 | `upscale` | `bool` | AI finishing: the ×2 upscale. |
| 8 | `dpi` | `int32` | The resolution tag in pixels per inch; 0 = leave the source's. |
| 9 | `original` | `bool` | Export the source file itself in place of the rendered picture. Counts only while allow_source_files is on. |
| 10 | `allow_quality_and_dpi` | `bool` | Export control: quality and resolution may be chosen. On by default. |
| 11 | `allow_source_files` | `bool` | Export control: source files may be exported. Off by default. |
| 12 | `overwrite` | `bool` | Replace a file of the same name in the export folder instead of adding " (2)". Off by default. |
| 13 | `scope` | `string` | Which photos of a duplicate group a day's or a search's export takes. A photo in no group is always exported, and a photo the user picked by hand (the viewer) is exported whatever this says. "distinct" (the default, also ""): the group's representative and the members that are not duplicates of it at the current duplicate threshold (their distance from the representative is above it). "representatives": only the group's representative. "all": every member of the group. |

### ExportSettingsRequest

Asks for the stored export settings.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `default_folder` | `string` | The folder the app uses when `folder` is empty, so the answer can say whether that folder is watched. |

### SetExportSettingsRequest

The export settings to store.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `settings` | [ExportSettings](#exportsettings) | All of them: what is stored is replaced, not merged. |
| 2 | `default_folder` | `string` | As in ExportSettingsRequest. |

### ExportSettingsResponse

The export settings as stored, and what is known of the export folder.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `settings` | [ExportSettings](#exportsettings) | The stored settings, or the defaults. |
| 2 | `stored` | `bool` | False: nothing was ever stored and `settings` holds the defaults. |
| 3 | `watched_location` | `string` | The media location the export folder is, or is inside; empty when it is in none. An export is only a file: it is never added to the catalogue by exporting. Inside a location it is found by that location's next scan, like any other new file there. |

### ExportRequest

What to export and how.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph to render. |
| 2 | `folder` | `string` | The destination directory. |
| 3 | `format` | `string` | One of ToolDescriptors.export_formats ("jpeg", "png", "tiff", and where the server can write them "heic", "webp", "avif"); "" = the server's default (ToolDescriptors.export_default_format). |
| 4 | `quality` | `int32` | Quality for JPEG, HEIC, WebP and AVIF, 1 to 100; 0 = the server's default. |
| 5 | `max_side` | `int32` | Limit on the longer side, in pixels; 0 = the full size. |
| 6 | `name_suffix` | `string` | The file is named <stem>-<suffix>.<ext>; "" = the applied recipe's name, or "edit", or for a photograph with no edits no suffix at all: <stem>.<ext>. |
| 7 | `denoise` | `double` | AI denoise run once over the rendered picture: 0 = off, otherwise the strength, up to 1. Needs ToolDescriptors.export_denoise_available. |
| 8 | `upscale` | `int32` | AI upscale after the size limit: 1 = off, 2 = twice the size. Needs ToolDescriptors.export_upscale_available. |
| 9 | `dpi` | `int32` | The resolution written into the file, in pixels per inch. It is a tag: the picture is not resampled. 0 = what the source's own data says. |
| 10 | `original` | `bool` | Copy the source file itself, untouched and under its own name, instead of rendering: format, quality, max_side, name_suffix, dpi, denoise and upscale do not apply, and the response's width and height are 0. |
| 11 | `overwrite` | `bool` | Replace a file of the same name in the folder instead of adding " (2)". The old file stays until the new one is whole. Never replaced, whatever this says: the source itself, a photograph of the catalogue, and anything that is not a regular file; the export then gets a fresh name. |

### ExportResponse

The file an export wrote.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `written_path` | `string` | Its absolute path. |
| 2 | `width` | `int32` | Its width in pixels. |
| 3 | `height` | `int32` | Its height in pixels. |
| 4 | `exif_copied` | `bool` | The source's EXIF data was copied into it. |
| 5 | `warning` | `string` | Why EXIF was not copied, or not completely; "" otherwise. |
| 6 | `replaced` | `bool` | An existing file of that name was replaced (ExportRequest.overwrite). |

### RecipeParameter

A knob a recipe exposes: its steps' values follow it (CAP-1b).

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The name the recipe's drivers use: lower-case letters, digits, "_". |
| 2 | `label` | `string` | The name shown to the user. |
| 3 | `min` | `double` | The lowest value. |
| 4 | `max` | `double` | The highest value. |
| 5 | `default_value` | `double` | The value the recipe is applied with unless another is given. |
| 6 | `value` | `double` | Where the knob stands on this chain. |
| 7 | `description` | `string` | What the knob does, in a sentence; may be empty. |

### SetChainParametersRequest

The knobs to move on a chain.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `chain_json` | `string` | The chain. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 2 | `group_id` | `string` | Which applied recipe: the `group.id` its top-level steps share. Empty: the steps that belong to no applied recipe. |
| 3 | `values` | `map<string, double>` | The new values by parameter id, each held within its limits. A name that is not a parameter of that recipe refuses the request. |
| 4 | `whole_chain` | `bool` | True: `group_id` is ignored and the whole chain is one recipe (a recipe's own chain, before it is applied). |
| 5 | `file_path` | `string` | The photograph the chain is on. A condition of that recipe that reads a parameter (`params.<id>`) is answered again and its step switched on or off; with "" only the conditions that read nothing of the photograph are. |

### SetChainParametersResponse

The chain with the knobs moved.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | False: the request was refused; `error_message` says why. |
| 2 | `error_message` | `string` | Why the request was refused; "" otherwise. |
| 3 | `chain_json` | `string` | The chain, as a node array. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`). |
| 4 | `resolved` | `int32` | How many values were written from the parameters. |
| 5 | `parameters` | list of [RecipeParameter](#recipeparameter) | The recipe's parameters as they now stand. |
| 6 | `conditions_changed` | `int32` | How many steps and branches a condition switched on or off. |
| 7 | `condition_errors` | list of `string` | Conditions that had no answer; their steps are as they were. |

### SceneSignal

A measure of the scene or a camera value that a tool's value can follow.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its name in a chain: "scene_brightness". |
| 2 | `label` | `string` | Its name for people: "Scene brightness". |
| 3 | `low_label` | `string` | What the low end means: "Dark". |
| 4 | `high_label` | `string` | What the high end means: "Bright". |
| 5 | `min` | `double` | The lowest value it takes. |
| 6 | `max` | `double` | The highest value it takes. |
| 7 | `advanced` | `bool` | A raw camera value (ISO, shutter, aperture), listed apart from the scene measures. |
| 8 | `available` | `bool` | The photograph has it. False without a file, and for a camera value the file does not record. |
| 9 | `value` | `double` | The photograph's reading; meaningful when `available`. |

### SceneSignalsRequest

Which photograph to read the signals for.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph; "" = list the signals without readings. |

### SceneSignalsResponse

The scene signals.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `signals` | list of [SceneSignal](#scenesignal) | Every signal this server offers, the scene measures first. |

### ResolveDriversRequest

A chain and the photograph it is to be made ready for.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `chain_json` | `string` | The chain. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |

### ResolveDriversResponse

The chain made ready for the photograph.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | False: the chain was refused; `error_message` says why. |
| 2 | `error_message` | `string` | Why the chain was refused; "" otherwise. |
| 3 | `chain_json` | `string` | The chain, as a node array. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`). |
| 4 | `resolved` | `int32` | How many values were written from signals. |
| 5 | `conditions_changed` | `int32` | How many steps and branches their condition switched on or off. |
| 6 | `condition_errors` | list of `string` | One message for each condition that has no answer for the photograph. Those steps are returned as they came. |

### Recipe

A stored recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its identifier; stable for the life of the recipe. |
| 2 | `name` | `string` | Its name, unique among recipes. |
| 3 | `description` | `string` | What it does, in a sentence. |
| 4 | `chain_json` | `string` | Its chain, as a node array. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`). |
| 5 | `node_count` | `int32` | How many top-level steps the chain has. |
| 6 | `includes_geometry` | `bool` | The chain crops, rotates or corrects perspective. |
| 7 | `source` | `string` | Where it came from: "user", "imported" or "builtin" (a starter). |
| 8 | `created_at` | `int64` | When it was created, in seconds since 1970 UTC. |
| 9 | `updated_at` | `int64` | When it last changed, in seconds since 1970 UTC. |
| 10 | `archived` | `bool` | Kept, but left out of the list clients offer. |

### RecipeList

The stored recipes.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `recipes` | list of [Recipe](#recipe) | By name, archived ones included. |

### SetRecipeArchivedRequest

Archive or restore one recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The recipe. |
| 2 | `archived` | `bool` | True to archive, false to restore. |

### SaveRecipeRequest

A new recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | Its name. |
| 2 | `description` | `string` | What it does; may be empty. |
| 3 | `chain_json` | `string` | The chain to save, as a node array or a whole document. Ignored when `from_file_path` is set. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 4 | `from_file_path` | `string` | Save this photograph's saved chain instead of `chain_json`. |
| 5 | `include_geometry` | `bool` | Keep crop, rotation and perspective steps. They are left out by default, because they rarely suit another photograph. |

### RecipeResponse

The recipe after a change, or why the change was refused.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was changed; `error_message` says why. |
| 2 | `error_message` | `string` | Why the change was refused; "" otherwise. |
| 3 | `recipe` | [Recipe](#recipe) | The recipe as it is now stored. |

### UpdateRecipeRequest

Changes to one recipe.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The recipe. |
| 2 | `name` | `string` | Its new name; "" = keep the name. |
| 3 | `description` | `string` | Its new description. |
| 4 | `set_chain` | `bool` | True: replace the chain with `chain_json`. |
| 5 | `chain_json` | `string` | The new chain; read only when `set_chain`. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |

### RecipeIdRequest

One recipe, by identifier.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The recipe. |

### ValidateChainRequest

A chain to check.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `chain_json` | `string` | The chain. JSON: [chain](../../pipeline/v1/pipeline.schema.json) (`$defs/chain`) or [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 2 | `file_path` | `string` | Check it against this photograph (its size, its crop); "" = check the chain on its own. |

### ValidateChainResponse

Whether the chain is sound.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | True: the chain can be saved and rendered. |
| 2 | `error_message` | `string` | Why it was refused, naming the step; "" otherwise. |
| 3 | `node_count` | `int32` | How many top-level steps it has. |

### CheckConditionRequest

A condition to check.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `expression` | `string` | The condition; "" = only list what a condition can read. CEL: [vurio.pipeline.v1](../../pipeline/v1/environment.yaml). |
| 2 | `file_path` | `string` | Answer it for this photograph; "" = check it without answering. |
| 3 | `parameters` | `map<string, double>` | The parameters of the recipe the condition belongs to, by id, each at the value its knob stands at: what `params.<id>` reads. A condition that reads one not listed here is refused. |

### ConditionField

One value a condition can read.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `path` | `string` | How a condition names it: "source.iso". |
| 2 | `kind` | `string` | "number", "text", "bool" or "time". A time is read through CEL's timestamp functions: source.capture_time.getHours(). |
| 3 | `optional` | `bool` | A photograph may be without it; a condition can test for it with has(). |
| 4 | `has_value` | `bool` | The photograph has it. Always false without a file. |
| 5 | `value_text` | `string` | The photograph's value, written out for display. |

### CheckConditionResponse

What the check found.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ok` | `bool` | True: the expression is a valid condition. False for an empty one. |
| 2 | `error_message` | `string` | The checker's message, or why the condition could not be answered; "" otherwise. |
| 3 | `answered` | `bool` | True: `answer` holds the photograph's answer. |
| 4 | `answer` | `bool` | The condition's answer for the photograph. |
| 5 | `fields` | list of [ConditionField](#conditionfield) | Everything a condition can read, in declaration order. |

### ApplyRecipeRequest

A recipe to apply and where.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `recipe_id` | `string` | The recipe. |
| 3 | `mode` | `string` | "replace" the photograph's chain, "append" to it, or "insert" into it at `index`. |
| 4 | `index` | `int32` | Where to insert, counted in top-level steps from 0. |
| 5 | `parameters` | `map<string, double>` | CAP-1b: values for the recipe's parameters, by id; one left out takes its default. A name the recipe does not have refuses the request. |

### RecipeIdsRequest

Several recipes, by identifier.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `ids` | list of `string` | The recipes; empty = all of them. |

### RecipesFile

The text of a pipeline file.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `json` | `string` | The file's text. JSON: [pipeline file](../../pipeline/v1/pipeline.schema.json). |

### LutRecord

One 3D colour table of the LUT library.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | What a LUT step calls it by: 64 hexadecimal characters, the SHA-256 of the table's size, domain and entries. |
| 2 | `name` | `string` | Its name: the one given when it was added, else the file's TITLE. |
| 3 | `size` | `int32` | N: the table has N × N × N entries. |
| 4 | `created_at` | `int64` | When it was added, in seconds since 1970 (UTC). |

### LutList

The LUT library.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `luts` | list of [LutRecord](#lutrecord) | The tables, by name. |

### AddLutRequest

A table to add.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | What to call it; "" = the file's TITLE, or "LUT" and the start of its id when the file has none. |
| 2 | `cube_text` | `string` | The text of a 3D `.cube` file (LUT_3D_SIZE 2 to 65). |

### LutIdRequest

One table, by identifier.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The table. |

### LutResponse

What became of a table.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was done; `error_message` says why. |
| 2 | `error_message` | `string` | Why not ("line 12: an entry is not three numbers"); "" otherwise. |
| 3 | `lut` | [LutRecord](#lutrecord) | The table as it is kept. Unset when `success` is false. |

### ImportRecipesRequest

A pipeline file to import.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `json` | `string` | The file's text. A file in the older "vurio-recipes" format is accepted too. JSON: [pipeline file](../../pipeline/v1/pipeline.schema.json). |
| 2 | `conflict_policy` | `string` | What to do when a name is already taken: "keep_both" (the new one is renamed), "replace" or "skip". |
| 3 | `check_only` | `bool` | True: check the file and store nothing. Every check an import makes is made (the format, each tool and its values, masks, conditions, parameters, calls of other recipes, colour tables); a recipe that would be accepted answers `outcome` "valid", one that would be refused "error" with the reason. Use it to try a pipeline file before offering it to anyone. |

### ImportOutcome

What became of one recipe in an imported file.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | The recipe's name in the file. |
| 2 | `outcome` | `string` | "imported", "renamed", "replaced", "skipped" or "error"; "valid" from a call with `check_only`. |
| 3 | `message` | `string` | The new name when renamed, the reason when refused or skipped; "" otherwise. |
| 4 | `recipe_id` | `string` | The stored recipe, to pass to ApplyRecipe and the other recipe calls: the one just stored or replaced, or the one already there when skipped. "" when the recipe was refused. From a call with `check_only`: the recipe that has this name now, if any. |

### ImportRecipesResult

What an import did.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: the text is not a pipeline file; `error_message` says why. |
| 2 | `error_message` | `string` | Why the file was refused as a whole; "" otherwise. |
| 3 | `imported` | `int32` | How many recipes were stored as new. |
| 4 | `replaced` | `int32` | How many replaced a stored recipe. |
| 5 | `skipped` | `int32` | How many were skipped. |
| 6 | `outcomes` | list of [ImportOutcome](#importoutcome) | One entry for each recipe in the file, in the file's order. |

### PickParamsRequest

A point picked on the picture, for one step.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `document_json` | `string` | The document being edited. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `node_id` | `string` | The step the values are for. |
| 4 | `x` | `double` | The point's horizontal position in the unedited picture, 0 at the left edge and 1 at the right. |
| 5 | `y` | `double` | The point's vertical position in the unedited picture, 0 at the top and 1 at the bottom. |

### PickParamsResponse

What the eyedropper found.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `values` | `map<string, double>` | Parameter name to value, each within the parameter's limits. When ToolDescriptor.pick_drag is set these are weights instead. |
| 2 | `note` | `string` | A remark to show the user; "" = none. |

### RenderPreviewRequest

One frame to render.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `document_json` | `string` | The document being edited; "" = the saved one. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `max_side` | `int32` | The frame's longer side, in pixels. |
| 4 | `quality` | `int32` | JPEG quality, 1 to 100; 0 = the server's default. |
| 5 | `seq` | `int64` | Returned in the frame, so a client can drop frames that arrive late. |
| 6 | `truncate_at_node_id` | `string` | Render the chain only up to this step, not including it: the frame is then exactly the picture that step receives. Used while cropping. |
| 7 | `before` | `bool` | Render the unedited picture, for a before/after comparison. |
| 8 | `solo_lane_id` | `string` | Show this branch alone, over mid-grey. |
| 9 | `overlay_lane_id` | `string` | Tint this branch's mask red over the normal render. |
| 10 | `focus_lane_id` | `string` | Darken and drain of colour wherever this branch's mask does not reach. |
| 11 | `accept_shared_frame` | `bool` | PIPE-OPT-1: the client runs on the server's machine and can take the frame as raw pixels in shared memory (PreviewFrame.shared) in place of a JPEG. A server that cannot do so answers with the JPEG. |

### PreviewFrame

A rendered frame.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `jpeg` | `bytes` | The frame, as a JPEG. |
| 2 | `width` | `int32` | The frame's width in pixels. |
| 3 | `height` | `int32` | The frame's height in pixels. |
| 4 | `seq` | `int64` | The request's `seq`. |
| 5 | `render_ms` | `int32` | Time spent rendering and encoding, in milliseconds. |
| 6 | `base_width` | `int32` | Width of the unedited picture at full resolution, upright. |
| 7 | `base_height` | `int32` | Height of the unedited picture at full resolution, upright. |
| 8 | `display_width` | `int32` | Width, at full resolution, of what the frame shows (after crop and rotation). |
| 9 | `display_height` | `int32` | Height, at full resolution, of what the frame shows. |
| 10 | `base_to_canvas` | list of `double` | Maps a position in the unedited picture (0..1 on each axis) to frame pixels, for drawing mask handles over the frame: 9 values, a 3x3 matrix row by row. An older server may send the 6 values of a 2x3 matrix. |
| 11 | `pending_lane_ids` | list of `string` | Branches whose detected mask is still being computed. They were rendered as if absent; a MediaReadyEvent "mask" follows. |
| 12 | `shared` | [SharedFrame](#sharedframe) | PIPE-OPT-1: set in place of `jpeg` when the request accepted it. |
| 13 | `stages` | list of [PreviewStage](#previewstage) | PIPE-OPT-1: where `render_ms` went, in the order the stages ran. |

### PreviewStage

One timed stage of a preview render.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | "base", "resume@<from>/<nodes>", a tool's id, "split", "colour run x<n>", "store", "fit", "pack" or "encode"; inside a split "fork", "lane steps", "lane mask", "lane box", "lane merge". |
| 2 | `ms` | `float` | Milliseconds. |
| 3 | `depth` | `int32` | 0 for a stage of the render itself; 1 and deeper for the parts of a split, which are already counted in the split's own stage. |

### SharedFrame

PIPE-OPT-1: a frame as raw pixels in a POSIX shared memory object, for
a client on the server's machine: nothing is encoded, sent or decoded.
The client opens `name`, maps `byte_count` bytes and unlinks the name;
the memory lives until it unmaps. A frame nobody collects is unlinked
by the server a few frames later.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | The object's name, for shm_open. |
| 2 | `bytes_per_row` | `int32` | Bytes in each row of pixels. |
| 3 | `byte_count` | `int64` | bytes_per_row x the frame's height. |
| 4 | `pixel_format` | `string` | "bgrx8": four bytes a pixel, blue, green, red and one unused, sRGB. |

### MaskSourceStatus

The state of one detected mask source.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The source: "subject", "sky", "people", "skin", "faces" or "prompt". |
| 2 | `backend` | `string` | What computes it: "vision", "onnx" or "database". |
| 3 | `model_path` | `string` | Where its model file is expected; "" when it needs none. |
| 4 | `available` | `bool` | It can be used on this machine. |
| 5 | `model_present` | `bool` | Its model file is there. |
| 6 | `loaded` | `bool` | Its model is loaded in memory. |
| 7 | `note` | `string` | Why it is unavailable, or another remark; "" otherwise. |

### MaskStatusResponse

The state of the detected-mask sources and their cache.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `sources` | list of [MaskSourceStatus](#masksourcestatus) | One entry for each detected source. |
| 2 | `cache_bytes` | `int64` | Size of the cached masks on disk, in bytes. |
| 3 | `cache_files` | `int32` | How many cached masks there are. |
| 4 | `pending` | `int32` | Detections queued or running. |
| 5 | `enabled` | `bool` | Detected masks are switched on in the server's configuration. |

### StepHistoryRequest

Where to move in the undo history.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `delta` | `int32` | Steps from the current position: -1 undoes, +1 redoes. |
| 3 | `index` | `int32` | The position to go to; read only when `use_index`. |
| 4 | `use_index` | `bool` | True: go to `index` and ignore `delta`. |

### HistoryStep

One step of the undo history.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `label` | `string` | What the edit did: "Rotate -2.5°". |
| 2 | `at` | `string` | When, as ISO-8601 in UTC. |

### HistorySnapshot

A named copy of the chain, kept beside the undo history.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its identifier. |
| 2 | `name` | `string` | Its name. |
| 3 | `at` | `string` | When it was saved, as ISO-8601 in UTC. |
| 4 | `node_count` | `int32` | How many top-level steps its chain has. |

### SnapshotRequest

An action on a snapshot.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `action` | `string` | "save", "restore", "rename" or "delete". |
| 3 | `name` | `string` | The name, for save and rename; "" on save = "Snapshot N". |
| 4 | `snapshot_id` | `string` | The snapshot, for restore, rename and delete. |

### ParamSpec

One parameter of a tool or a mask source: its type, limits and default.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its name in a chain's `params`. |
| 2 | `label` | `string` | Its name for people. |
| 3 | `kind` | `string` | "number", "integer", "enum", "bool", "text", "curve" or "strokes". |
| 4 | `min` | `double` | The lowest value (number, integer). |
| 5 | `max` | `double` | The highest value (number, integer). |
| 6 | `step` | `double` | The step between values a control should offer; 0 = continuous. |
| 7 | `default_value` | `double` | The default (number, integer). |
| 8 | `default_option` | `string` | The default (enum). |
| 9 | `options` | list of `string` | The values an enum takes. |
| 10 | `default_json` | `string` | The default of an array-valued kind, as JSON. A "curve" is [[x, y], ...]: 2 to 16 points with x strictly increasing in 0..1. "strokes" is [{r, e, p: [[x, y], ...]}, ...]: at most 200 brush strokes, positioned in the unedited picture. |
| 11 | `group` | `string` | Parameters sharing a group are shown one group at a time (the colour bands of HSL, the channels of Curves); "" = not grouped. |
| 12 | `presets` | list of [ParamPreset](#parampreset) | For an enum whose options are shortcuts for values of OTHER parameters: picking an option that has a preset sets those parameters. |
| 13 | `custom_option` | `string` | The option to select when a parameter named by a preset is changed by hand; "" = none. |
| 14 | `track_colors` | list of `string` | "#RRGGBB" colours for the slider's track, left to right; empty = a plain track. |
| 15 | `description` | `string` | What the parameter does, in words: its unit, which way a larger value goes, what leaves the picture unchanged. For a tooltip, and for an agent choosing a value. English. |

### ParamPreset

The parameter values an enum option stands for.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `option` | `string` | The option. |
| 2 | `values` | `map<string, double>` | Parameter name to value. |

### ToolDescriptor

One tool, or one mask source: what it is called, what it takes and
where it may be placed.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | Its name in a chain: a step's "tool", or a mask component's "source". |
| 2 | `label` | `string` | Its name for people. |
| 3 | `version` | `int32` | The version of its parameters this server writes. A chain carrying an older version is upgraded when it is read. |
| 4 | `params` | list of [ParamSpec](#paramspec) | Its parameters. |
| 5 | `category` | `string` | How the engine uses it: "geometry" (changes the picture's shape), "raster" (works on neighbouring pixels), "layer" (works pixel by pixel and can be blended), "mask" (a mask source) or "split" (starts branches). |
| 6 | `icon` | `string` | An SF Symbols icon name. |
| 7 | `lane_allowed` | `bool` | It may be used inside a branch. False for geometry: a branch must keep the picture's shape. |
| 8 | `resolution_dependent` | `bool` | Its result depends on the size of the picture it is given, so a small preview only approximates it. |
| 9 | `summary` | `string` | A one-line summary of a step's settings, with "{param:format}" placeholders. |
| 10 | `active_at_defaults` | `bool` | It changes the picture even with every parameter at its default. |
| 11 | `pick_hint` | `string` | Not empty: the tool has an eyedropper (PreviewService.PickParams), and this says what to click on. |
| 12 | `pick_drag` | `bool` | False: PickParams returns the values to set, for one click. True: it returns a weight for each parameter, and the client moves those parameters together in that ratio while the button is held. |
| 13 | `description` | `string` | What the tool is for and when to choose it over its neighbours, in words. English. |

### ToolDescriptors

Everything a client needs to build its editing controls.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `tools` | list of [ToolDescriptor](#tooldescriptor) | The tools, by category and then by label. |
| 2 | `document_version` | `int32` | The document version this server writes. |
| 3 | `blend_modes` | list of `string` | The blend modes a step or a branch may use. |
| 4 | `mask_sources` | list of [ToolDescriptor](#tooldescriptor) | The mask sources a branch may use. |
| 5 | `export_default_format` | `string` | The export format used when a request names none. |
| 6 | `export_default_quality` | `int32` | The JPEG quality used when a request names none. |
| 7 | `export_denoise_available` | `bool` | AI denoise on export can be used. |
| 8 | `export_upscale_available` | `bool` | AI upscale on export can be used. |
| 9 | `pipeline_environment` | `string` | The CEL environment conditions are written in: "vurio.pipeline.v1". |
| 10 | `pipeline_minor` | `int32` | The pipeline specification this server reads is version 1.<minor>. |
| 11 | `features` | list of `string` | Everything a pipeline may require that this server has, as the names a pipeline file's `requires` uses: "tool.grain@1", "mask.sky@1", "blend.screen", "signal.iso", "field.source.iso". A tool or mask source is listed at its newest version and read at every older one. |
| 12 | `export_formats` | list of `string` | The formats ExportRendered can write here, in the order to offer them: "jpeg", "png", "tiff", then "heic", "webp" and "avif" when the server's encoders have them. |
| 13 | `working_space` | `string` | The space a chain's steps work in: "linear-srgb", linear light with the sRGB primaries (spec/pipeline/v1/rendering.md). |
| 14 | `engine_epoch` | `int32` | Raised whenever what a chain does to pixels changes. A render kept under another epoch is stale. |

### AdjustmentsFileRequest

One photograph, by path.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |

### LensProfileRequest

Which photograph to find a lens profile for.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `lens` | `string` | A lens by the name the profiles know it by, taken from an earlier reply's `candidates`: use that lens. Empty: find the lens from what the file says. |

### LensProfileResponse

The lens profile found for a photograph.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `found` | `bool` | True: `params_json` holds settings. False: `message` says why not. |
| 2 | `message` | `string` | Why nothing was found, or which of the three corrections the profile lacks. Empty when all three were found. |
| 3 | `camera` | `string` | The camera, by the profiles' name. Empty when the camera is unknown. |
| 4 | `lens` | `string` | The lens, by the profiles' name. Empty when none was matched. |
| 5 | `params_json` | `string` | The `lens` tool's params: the numbers of the corrections found and `profile`, a line naming the lens, focal length and aperture. Values are held inside the tool's limits. Empty when nothing was found. |
| 6 | `candidates` | list of `string` | When the camera is known and the lens is not: the lenses that fit the camera's mount and are calibrated at this focal length, by name, to choose from. Send one back in `LensProfileRequest.lens`. |
| 7 | `focal_length` | `double` | The focal length the file records, in millimetres. 0: not recorded. |
| 8 | `aperture` | `double` | The f-number the file records. 0: not recorded; vignetting cannot be found without it. |
| 9 | `distortion` | `bool` | The profile had a distortion calibration. |
| 10 | `colour_fringes` | `bool` | The profile had a lateral colour (fringes) calibration. |
| 11 | `vignetting` | `bool` | The profile had a vignetting calibration near this focal length and aperture. |

### AdjustmentDocumentResponse

A photograph's saved edit.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `has_adjustments` | `bool` | False: the photograph has no edit. |
| 2 | `document_json` | `string` | The document; "" when there is none. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `render_revision` | `int32` | Counts the photograph's saved edits; a cached render belongs to one revision. 0 = no edit. |
| 4 | `display_width` | `int32` | Width of the edited picture at full resolution; 0 = unknown. |
| 5 | `display_height` | `int32` | Height of the edited picture at full resolution; 0 = unknown. |
| 6 | `sidecar_spooled` | `bool` | The sidecar file is queued until its folder can be reached. |
| 7 | `sidecar_path` | `string` | Where the sidecar file is: its place, or the queue. |
| 8 | `history_index` | `int32` | The current position in the undo history, counted from 0. |
| 9 | `history_steps` | list of [HistoryStep](#historystep) | The undo history, oldest first. |
| 10 | `snapshots` | list of [HistorySnapshot](#historysnapshot) | The named snapshots. |

### SetAdjustmentsRequest

An edit to save.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `file_path` | `string` | The photograph. |
| 2 | `document_json` | `string` | The complete document. An empty chain with no history deletes the edit. JSON: [document](../../pipeline/v1/pipeline.schema.json) (`$defs/document`). |
| 3 | `step_label` | `string` | What this edit did, for the history list: "Rotate -2.5°". |

### SetAdjustmentsResponse

The photograph's state after a save.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was saved; `error_message` says why. |
| 2 | `error_message` | `string` | Why the edit was refused; "" otherwise. |
| 3 | `render_revision` | `int32` | The new revision (see AdjustmentDocumentResponse.render_revision). |
| 4 | `display_width` | `int32` | Width of the edited picture at full resolution; 0 = unknown. |
| 5 | `display_height` | `int32` | Height of the edited picture at full resolution; 0 = unknown. |
| 6 | `sidecar_spooled` | `bool` | The sidecar file is queued until its folder can be reached. |
| 7 | `sidecar_path` | `string` | Where the sidecar file is: its place, or the queue. |
| 8 | `history_index` | `int32` | The current position in the undo history, counted from 0. |
| 9 | `history_steps` | list of [HistoryStep](#historystep) | The undo history, oldest first. |
| 10 | `snapshots` | list of [HistorySnapshot](#historysnapshot) | The named snapshots. |

### EditsRootRequest

One media location, by path.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `location_path` | `string` | The location's folder. |

### EditsRootResponse

Where a location's sidecar files are kept.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `edits_root` | `string` | The folder in use. |
| 2 | `is_default` | `bool` | True: it is the location itself. |
| 3 | `sidecar_count` | `int32` | How many sidecar files are in place for this location. |
| 4 | `spooled_count` | `int32` | How many are queued, waiting for the folder to be reachable. |

### SetEditsRootRequest

A new sidecar folder for a location.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `location_path` | `string` | The location's folder. |
| 2 | `edits_root` | `string` | The new folder; "" = the location itself. |

### SetEditsRootResponse

What changing the sidecar folder did.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False: nothing was changed; `error_message` says why. |
| 2 | `error_message` | `string` | Why the change was refused; "" otherwise. |
| 3 | `moved` | `int32` | How many sidecar files were moved. |
| 4 | `failed` | `int32` | How many could not be moved. |
| 5 | `conflicting_location` | `string` | The location that already uses the folder or overlaps it, when that is why the change was refused. |

### AddToCatalogueRequest

What to add and how.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `paths` | list of `string` | Absolute paths of files and folders. |
| 2 | `link` | `bool` | True to link, false to import (copy). |

### AddToCatalogueResponse

What became of each thing that was to be added. The counts are of files
unless said otherwise.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | False when nothing was done because no catalogue is open. True otherwise, even if every file failed. |
| 2 | `error_message` | `string` | "No catalogue is open." when `success` is false; "" otherwise. |
| 3 | `imported` | `int32` | How many files were copied in. 0 when linking. |
| 4 | `linked` | `int32` | How many files were linked. 0 when importing. |
| 5 | `folders_linked` | `int32` | How many folders became locations, to be scanned. 0 when importing. |
| 6 | `already_present` | `int32` | How many were in the catalogue already and left as they were: a file with the same content imported before under that name and day, a file already linked, a file or folder inside the catalogue's own folder, a folder that is a location already. |
| 7 | `skipped` | list of `string` | The paths of files left out because the catalogue does not take that kind of file. |
| 8 | `failed` | list of `string` | One entry per path that could not be added, as "path: reason", e.g. "/a/b.jpg: not found". |
| 9 | `destination` | `string` | Import: the folder the day folders are in, <catalogue>/vurio. "" when linking. |

### Catalogue

One catalogue in the app's list.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The catalogue's identity, given when it is made and kept in its folder. It does not change with a rename or a move. |
| 2 | `name` | `string` | The name shown to the user; also the name of its folder. Unique in the list. |
| 3 | `path` | `string` | The absolute path of its folder, as last recorded. |
| 4 | `created_at` | `int64` | When it was made, Unix seconds. |
| 5 | `last_opened_at` | `int64` | When a server last opened it, Unix seconds; 0 when never. |
| 6 | `current` | `bool` | True when it is the one open in this server. Set in ListCatalogues and GetCurrentCatalogue; always false in a CatalogueActionResponse. |
| 7 | `available` | `bool` | True when its folder is at `path` and holds this catalogue. In a CatalogueActionResponse it is not checked and repeats `success`. |
| 8 | `is_default` | `bool` | True when it is the one a launch opens. There is always one once a catalogue has been opened. |

### CatalogueList

The catalogues the app knows.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `catalogues` | list of [Catalogue](#catalogue) | The catalogues, the most recently opened first. |
| 2 | `default_parent` | `string` | The absolute path of the folder a new catalogue goes into unless another is given; normally ~/Pictures/Vurio. |

### CurrentCatalogue

What this server runs on.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `open` | `bool` | True when the catalogue below is open. False when it could not be opened and the server runs on an empty stand-in that is thrown away when it stops. |
| 2 | `problem` | `string` | Why the catalogue is not open; "" when it is. One of: unknown (no catalogue of that name or id), missing (its folder is not there), not_a_catalogue (the folder holds no catalogue), wrong_catalogue (it holds another one), in_use (another server has it open), unusable (the folder could not be prepared or the database is damaged). |
| 3 | `detail` | `string` | A sentence for the user about `problem`; "" when open. |
| 4 | `catalogue` | [Catalogue](#catalogue) | The open catalogue, or the one that could not be opened. For `unknown` only its name is set, to what was asked for. |
| 5 | `notice` | `string` | Why a rename, move or deletion asked for before the last restart failed, as a sentence for the user; "" when nothing failed. The server returns it on every call until it starts again, so a client shows it once. |

### CreateCatalogueRequest

A catalogue to make.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `name` | `string` | Its name, which is also its folder's name: 1 to 100 bytes, no "/", ":", "\" or control characters, no space at either end, no dot at the start. |
| 2 | `parent` | `string` | The absolute path of the folder to make it in. "" means the default parent (CatalogueList.default_parent). |

### CatalogueIdRequest

Names a catalogue.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The catalogue's `id` from the list. |

### RenameCatalogueRequest

A new name for a catalogue.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The catalogue's `id` from the list. |
| 2 | `name` | `string` | The new name, under the rules of CreateCatalogueRequest.name. |

### MoveCatalogueRequest

A new place for a catalogue.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The catalogue's `id` from the list. |
| 2 | `parent` | `string` | The absolute path of the folder to move it into. Must not be empty; there is no default here. |

### LocateCatalogueRequest

Where a catalogue's folder is now.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `id` | `string` | The catalogue's `id` from the list. |
| 2 | `folder` | `string` | The absolute path of the catalogue's folder itself, not of its parent. |

### CatalogueActionResponse

What became of an action on a catalogue.

| # | Field | Type | Meaning |
|---|---|---|---|
| 1 | `success` | `bool` | True when the action was done, or was accepted and will be done as the server starts again (`restarting`). |
| 2 | `error_message` | `string` | Why the action was refused, as a sentence for the user; "" otherwise. |
| 3 | `catalogue` | [Catalogue](#catalogue) | The catalogue as it stands after the action; before it, when the action is put off to the restart or was refused. Not set when the id was not in the list or a new catalogue could not be made. Its `current` is always false and its `available` repeats `success`. |
| 4 | `restarting` | `bool` | True when the server starts again about 0.4 seconds after this reply. Calls and streams then end, and the client pairs with the new server as it does at launch. |
| 5 | `kept_folder` | `string` | DeleteCatalogue: the absolute path of the folder the imported photos are still in. "" when there were none, and for every other call. |
| 6 | `kept_files` | `int32` | DeleteCatalogue: how many files were kept in `kept_folder`. 0 for every other call. |

## Enums

### DuplicateGroupUpdate.UpdateType

What changed. The server sends RELOAD only.

| # | Value | Meaning |
|---|---|---|
| 0 | `ADDED` | A group was made; `group` holds it and `index` its row. Never sent: the duplicate finder reports every change as RELOAD. |
| 1 | `UPDATED` | A group's members changed; `group` holds it and `index` its row. Never sent. |
| 2 | `DELETED` | A group was removed. Never sent: the server has no code that sends it. |
| 3 | `RELOAD` | The duplicate finder rebuilt the groups: groups may have been added, dropped, merged or moved to another row. The client fetches the pages it shows again and finds its place with GetGroupIndex. `index` and `group` are not set. |

