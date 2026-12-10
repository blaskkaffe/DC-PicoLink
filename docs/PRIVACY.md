# DC-PicoLink save backups: privacy

DC-PicoLink is a box you build and run at home. Its **Save backups** feature copies your Dreamcast
VMU saves to a cloud folder of yours (Google Drive or a WebDAV server you choose).

* **What it reads and writes in Google Drive:** only the files and folders it made itself (the
  `drive.file` permission): the folder `DC-PicoLink saves` and the save files in it. It cannot see
  any other file in your Drive.
* **Where your data goes:** straight from your box to your own Drive or WebDAV server. There is no
  DC-PicoLink server; nobody else gets your saves, your sign-in or any other data.
* **What the box keeps:** your saves (in its own flash memory), the Google sign-in token or the
  WebDAV user name and password, in the box only. **Sign out** on the box's page removes the
  Google token; Google's [account permissions page](https://myaccount.google.com/permissions)
  removes the box's access too.
* **Deleting:** saves deleted on the box stay in the cloud; delete the folder there to remove them.

Questions: [GitHub issues](https://github.com/blaskkaffe/DC-PicoLink/issues).
