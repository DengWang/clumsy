# clumsy

__clumsy makes your network condition on Windows significantly worse, but in a managed and interactive manner.__

Leveraging the awesome [WinDivert](http://reqrypt.org/windivert.html), clumsy stops living network packets and capture them, lag/drop/tamper/.. the packets on demand, then send them away. Whether you want to track down weird bugs related to broken network, or evaluate your application on poor connections, clumsy will come in handy:

* No installation.
* No need for proxy setup or code change in your application.
* System wide network capturing means it works on any application.
* Works even if you're offline (ie, connecting from localhost to localhost).
* Your application keeps running, while clumsy can start and stop anytime.
* Interactive control how bad the network can be, with enough visual feedback to tell you what's going on.

See the [upstream site](https://jagt.github.io/clumsy/) for background. This fork's supported Windows build is `bash scripts/build-mingw.sh`; see [CONTROL.md](CONTROL.md#构建与运行) for requirements and runtime files. Zig and GENie are legacy build paths and are not part of this fork's release validation.


## Details

Simulate network latency, delay, packet loss with clumsy on Windows 7/8/10:

![](clumsy-demo.gif)


## License

MIT

## Filter drafts

The rule draft starts empty. Choose a target template and add it explicitly, or add a blank rule. The local UDP 5056 loopback template is never added automatically. Adding a template keeps any rules you deliberately added earlier.

Check the direction and rule combination above the list, and each rule's protocol, address and port in the list. Validate before applying. The status next to the draft shows what is running independently of the current edits; expand the details to compare the two read-only expressions. Editing, validating, or loading a draft never changes the running filter.

Select **查看完整规则** to see and copy long address or port lists without changing the draft. Saving a named target requires deliberately activating Save; Enter in the name field does not submit. Overwrite, Delete and Replace Draft confirmations start on Cancel (Esc also cancels). Use Tab to focus the action and Space to activate it, or click it.

## Tests

Run `bash tests/run-filter-builder.sh` for the portable expression-generator checks. This suite uses a fixed resolver and does not exercise the Windows UI, timer, or driver.
