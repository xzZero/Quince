// Dependency-free dev server for the P2 E3 localhost forwarding check.
require('http').createServer((req, res) => res.end('wsmac devserver\n')).listen(3000, 'localhost', () => console.log('listening on localhost:3000'));
