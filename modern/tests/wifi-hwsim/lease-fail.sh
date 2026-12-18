#!/bin/sh
# Negative control: a lease hook refuses configuration; the client alone
# must not establish network readiness merely by returning exit zero.
case "$1" in bound|renew) echo failed >/runconfig/sdk-hook-failed; exit 23 ;; esac
